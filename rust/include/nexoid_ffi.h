#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Frees any UTF-8 JSON string returned by a nexoid_*_json FFI function. */
void nexoid_ffi_free_string(char *ptr);

/* --- Wave 1: nexoid-audit (XbpsSecurityVerifier) --- */
char *nexoid_audit_script_json(const char *req_json);
char *nexoid_audit_entry_json(const char *req_json);
char *nexoid_audit_archive_json(const char *req_json);
char *nexoid_locate_archive_json(const char *req_json);

/* --- Wave 2a: nexoid-maintdb (MaintenanceDatabase) --- */
char *nexoid_maintdb_defaults_json(const char *req_json);
char *nexoid_maintdb_clean_display_json(const char *req_json);
char *nexoid_maintdb_normalize_log_json(const char *req_json);
char *nexoid_maintdb_suggest_pattern_json(const char *req_json);
char *nexoid_maintdb_build_merged_regex_json(const char *req_json);
char *nexoid_maintdb_split_branches_json(const char *req_json);
char *nexoid_maintdb_validate_pattern_json(const char *req_json);
char *nexoid_maintdb_matches_json(const char *req_json);
char *nexoid_maintdb_load_file_json(const char *req_json);
char *nexoid_maintdb_serialize_json(const char *req_json);
char *nexoid_maintdb_inspect_backup_json(const char *req_json);

/* --- Wave 2b: nexoid-hosted (HostedAppEngine) --- */
char *nexoid_hosted_detect_json(const char *req_json);
char *nexoid_hosted_resolve_json(const char *req_json);
char *nexoid_hosted_parse_lutris_yaml_json(const char *req_json);

/* --- Wave 2b: nexoid-storage (LiveStorageAnalyzer) --- */
char *nexoid_storage_inspect_config_json(const char *req_json);
char *nexoid_storage_inspect_path_json(const char *req_json);
char *nexoid_storage_analyze_flatpak_json(const char *req_json);
char *nexoid_storage_analyze_appimage_json(const char *req_json);

/* --- Wave 2c: nexoid-resolver (AppPathResolver) --- */
char *nexoid_resolver_parse_rules_json(const char *req_json);
char *nexoid_resolver_is_protected_json(const char *req_json);
char *nexoid_resolver_heuristics_json(const char *req_json);
char *nexoid_resolver_heuristics_batch_json(const char *req_json);
char *nexoid_resolver_dedup_json(const char *req_json);
int64_t nexoid_compute_path_size(const char *path, int32_t *item_count, const uint8_t *cancel_flag);

/* --- Wave 3: nexoid-appimg (ELF / SquashFS / PNG / SVG / SHA-256) --- */
char *nexoid_appimg_validate_json(const char *req_json);
char *nexoid_appimg_sha256_file_json(const char *req_json);
uint8_t nexoid_appimg_detect_icon(const uint8_t *data, size_t len);

/* --- Wave 3: nexoid-proc (ProcessMonitor /proc & matcher) --- */
char *nexoid_proc_scan_user_json(const char *req_json);
char *nexoid_proc_status_for_app_json(const char *req_json);
char *nexoid_proc_is_critical_json(const char *req_json);

/* --- Wave 3: nexoid-orphans (OrphanScanner) --- */
char *nexoid_orphans_capture_env_json(const char *req_json);
char *nexoid_orphans_scan_json(const char *req_json);

#ifdef __cplusplus
}
#endif

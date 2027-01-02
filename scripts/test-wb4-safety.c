// Adversarial safety test harness for WB4-01 (Bulk Rename planner bounds & validation)
// and WB4-03 (Managed copy/paste canonical self/descendant containment & zero-mutation preflight).
#include "../wb_files/c/files_win32.c"

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "WB4 safety test FAILED at line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static int test_wb4_01_bulk_rename(void) {
    char old_names[4][780];
    char new_names[4][780];
    int conflicts[4];
    BulkRenameCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.old_names = old_names;
    ctx.new_names = new_names;
    ctx.conflicts = conflicts;
    g_row_cnt = 0;

    // 1. Adversarial stack-overflow trigger: 255-char filename with 30 'a' chars replaced by 100-char string (>3000 bytes!)
    memset(old_names, 0, sizeof(old_names));
    memset(new_names, 0, sizeof(new_names));
    for (int i = 0; i < 30; ++i) old_names[0][i] = 'a';
    for (int i = 30; i < 251; ++i) old_names[0][i] = 'x';
    memcpy(old_names[0] + 251, ".txt", 5);
    char rep100[101];
    memset(rep100, 'R', 100);
    rep100[100] = '\0';
    ctx.count = 1;
    br_compute_plan(&ctx, "", "a", rep100);
    REQUIRE(ctx.has_conflict == 1);
    REQUIRE(conflicts[0] == 1);
    REQUIRE(strlen(new_names[0]) < 780);

    // 2. Prefix {n} expansion overflow (> 256 bytes)
    char pref260[261];
    memset(pref260, 'P', 260);
    pref260[260] = '\0';
    strcpy(old_names[0], "doc.txt");
    ctx.count = 1;
    br_compute_plan(&ctx, pref260, "", "");
    REQUIRE(ctx.has_conflict == 1);
    REQUIRE(conflicts[0] == 1);

    // 3. Exact 255 UTF-16 code units allowed; 256 UTF-16 code units rejected
    memset(old_names[0], 'm', 255); old_names[0][255] = '\0';
    ctx.count = 1;
    br_compute_plan(&ctx, "", "", "");
    REQUIRE(ctx.has_conflict == 0);
    REQUIRE(conflicts[0] == 0);

    br_compute_plan(&ctx, "1", "", ""); // 256 code units
    REQUIRE(ctx.has_conflict == 1);
    REQUIRE(conflicts[0] == 1);

    // 4. Multi-byte UTF-8 (256 U+00E9 'e-acute' = 512 UTF-8 bytes < 780, but 256 UTF-16 units > 255)
    memset(old_names[0], 0, 780);
    for (int i = 0; i < 256; ++i) { old_names[0][i * 2] = (char)0xC3; old_names[0][i * 2 + 1] = (char)0xA9; }
    old_names[0][512] = '\0';
    ctx.count = 1;
    br_compute_plan(&ctx, "", "", "");
    REQUIRE(ctx.has_conflict == 1);
    REQUIRE(conflicts[0] == 1);

    // 5. 0, 1, and multiple matches round-trip cleanly
    strcpy(old_names[0], "report_2025.txt");
    strcpy(old_names[1], "notes_2025_2025.txt");
    strcpy(old_names[2], "plain.txt");
    ctx.count = 3;
    br_compute_plan(&ctx, "{n}_", "2025", "2026");
    REQUIRE(ctx.has_conflict == 0);
    REQUIRE(strcmp(new_names[0], "1_report_2026.txt") == 0);
    REQUIRE(strcmp(new_names[1], "2_notes_2026_2026.txt") == 0);
    REQUIRE(strcmp(new_names[2], "3_plain.txt") == 0);

    // 6. Reserved Windows names & invalid chars & trailing dot/space
    strcpy(old_names[0], "CON.txt");
    strcpy(old_names[1], "ok.txt");
    ctx.count = 2;
    br_compute_plan(&ctx, "", "", "");
    REQUIRE(ctx.has_conflict == 1 && conflicts[0] == 1 && conflicts[1] == 0);

    strcpy(old_names[0], "bad.txt");
    ctx.count = 1;
    br_compute_plan(&ctx, "", "bad", "a:b");
    REQUIRE(ctx.has_conflict == 1 && conflicts[0] == 1);

    br_compute_plan(&ctx, "", ".txt", ".");
    REQUIRE(ctx.has_conflict == 1 && conflicts[0] == 1);

    // 7. Duplicate case-insensitive target conflict
    strcpy(old_names[0], "alpha.txt");
    strcpy(old_names[1], "ALPHA.txt");
    ctx.count = 2;
    br_compute_plan(&ctx, "", "", "");
    REQUIRE(ctx.has_conflict == 1 && conflicts[1] == 1);

    printf("[PASS] WB4-01: bounds-safe Bulk Rename planner (overflow, 255 UTF-16 limit, multi-byte, reserved, matches, collisions)\n");
    return 0;
}

static int test_wb4_03_copy_containment(const char* root_u8) {
    // root_u8 contains:
    //   Data\hello.txt
    //   Data\Sub\inner.txt
    //   EmptyDir\
    //   LinkToData -> junction pointing to Data
    char p_data[1024], p_data_sub[1024], p_data_case[1024], p_data_ext[1024];
    char p_data2[1024], p_empty[1024], p_empty_dst[1024], p_link_sub[1024];
    snprintf(p_data, sizeof(p_data), "%s\\Data", root_u8);
    snprintf(p_data_sub, sizeof(p_data_sub), "%s\\Data\\Sub\\NestedCopy", root_u8);
    snprintf(p_data_case, sizeof(p_data_case), "%s/DATA/sub/CaseCopy/", root_u8);
    snprintf(p_data_ext, sizeof(p_data_ext), "\\\\?\\%s\\Data\\ExtCopy", root_u8);
    snprintf(p_data2, sizeof(p_data2), "%s\\Data2", root_u8);
    snprintf(p_empty, sizeof(p_empty), "%s\\EmptyDir", root_u8);
    snprintf(p_empty_dst, sizeof(p_empty_dst), "%s\\EmptyDst", root_u8);
    snprintf(p_link_sub, sizeof(p_link_sub), "%s\\LinkToData\\ViaJunction", root_u8);

    WCHAR w_data[1100], w_sub[1100], w_case[1100], w_ext[1100], w_data2[1100], w_empty[1100], w_empty_dst[1100], w_link_sub[1100];
    REQUIRE(utf8_to_wide_ext(p_data, w_data, ARRAYSIZE(w_data)));
    REQUIRE(utf8_to_wide_ext(p_data_sub, w_sub, ARRAYSIZE(w_sub)));
    REQUIRE(utf8_to_wide_ext(p_data_case, w_case, ARRAYSIZE(w_case)));
    MultiByteToWideChar(CP_UTF8, 0, p_data_ext, -1, w_ext, ARRAYSIZE(w_ext));
    REQUIRE(utf8_to_wide_ext(p_data2, w_data2, ARRAYSIZE(w_data2)));
    REQUIRE(utf8_to_wide_ext(p_empty, w_empty, ARRAYSIZE(w_empty)));
    REQUIRE(utf8_to_wide_ext(p_empty_dst, w_empty_dst, ARRAYSIZE(w_empty_dst)));
    REQUIRE(utf8_to_wide_ext(p_link_sub, w_link_sub, ARRAYSIZE(w_link_sub)));

    // Direct containment checks
    REQUIRE(xfer_is_same_or_descendant(w_data, w_data) == 1);      // self
    REQUIRE(xfer_is_same_or_descendant(w_data, w_sub) == 1);       // descendant
    REQUIRE(xfer_is_same_or_descendant(w_data, w_case) == 1);      // case + forward slash + trailing slash
    REQUIRE(xfer_is_same_or_descendant(w_data, w_ext) == 1);       // \\?\ long path prefix
    REQUIRE(xfer_is_same_or_descendant(w_data, w_link_sub) == 1);  // junction parent resolving inside Data!
    REQUIRE(xfer_is_same_or_descendant(w_data, w_data2) == 0);     // sibling prefix lookalike MUST be allowed!

    // End-to-end wb_files_transfer_copy adversarial checks: ZERO mutations on blocked targets!
    uint8_t out[1024];
    int32_t n = wb_files_transfer_copy((const uint8_t*)p_data, strlen(p_data), (const uint8_t*)p_data_sub, strlen(p_data_sub), FM_COL_RENAME, out, sizeof(out));
    REQUIRE(n > 0 && strstr((const char*)out, "self_or_descendant") != NULL);
    REQUIRE(GetFileAttributesW(w_sub) == INVALID_FILE_ATTRIBUTES);

    n = wb_files_transfer_copy((const uint8_t*)p_data, strlen(p_data), (const uint8_t*)p_link_sub, strlen(p_link_sub), FM_COL_RENAME, out, sizeof(out));
    REQUIRE(n > 0 && strstr((const char*)out, "self_or_descendant") != NULL);
    REQUIRE(GetFileAttributesW(w_link_sub) == INVALID_FILE_ATTRIBUTES);

    n = wb_files_transfer_copy((const uint8_t*)p_data, strlen(p_data), (const uint8_t*)p_data_case, strlen(p_data_case), FM_COL_RENAME, out, sizeof(out));
    REQUIRE(n > 0 && strstr((const char*)out, "self_or_descendant") != NULL);
    REQUIRE(GetFileAttributesW(w_case) == INVALID_FILE_ATTRIBUTES);

    // Empty-tree collection must leave ZERO destination directory side effects!
    ManagedJob* jobs = NULL; int jcnt = 0, jcap = 0; LONGLONG tot_b = 0; LONG failed = 0;
    xfer_collect_tree(w_empty, w_empty_dst, &jobs, &jcnt, &jcap, &tot_b, &failed, 0, 0);
    xfer_free_jobs(jobs, jcnt);
    REQUIRE(jcnt == 0 && failed == 0);
    REQUIRE(GetFileAttributesW(w_empty_dst) == INVALID_FILE_ATTRIBUTES);

    // Sibling prefix lookalike (Data -> Data2) MUST succeed cleanly and copy both files!
    n = wb_files_transfer_copy((const uint8_t*)p_data, strlen(p_data), (const uint8_t*)p_data2, strlen(p_data2), FM_COL_RENAME, out, sizeof(out));
    REQUIRE(n > 0 && strstr((const char*)out, "\"copied\":2,") != NULL && strstr((const char*)out, "\"failed\":0,") != NULL);
    char check_f[1024];
    snprintf(check_f, sizeof(check_f), "%s\\Data2\\Sub\\inner.txt", root_u8);
    WCHAR w_chk[1100];
    REQUIRE(utf8_to_wide_ext(check_f, w_chk, ARRAYSIZE(w_chk)));
    REQUIRE(GetFileAttributesW(w_chk) != INVALID_FILE_ATTRIBUTES);

    printf("[PASS] WB4-03: canonical self/descendant/case/long-path/junction blocked with 0 mutations; empty dir 0 side effects; sibling Data->Data2 copied 2 files\n");
    return 0;
}

int main(int argc, char** argv) {
    REQUIRE(argc == 2);
    if (test_wb4_01_bulk_rename() != 0) return 1;
    if (test_wb4_03_copy_containment(argv[1]) != 0) return 1;
    printf("ALL WB4-01 & WB4-03 SAFETY TESTS PASSED\n");
    return 0;
}

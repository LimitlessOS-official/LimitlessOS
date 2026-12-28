/* Exercise the kernel's private record parser in the host process. The
 * unused login/driver functions are discarded at link time. */
#include "../../kernel/arch/x86_64/auth.c"
extern int puts(const char *);
static u32 failures;
static const char *disk_record;
static u32 disk_error, disk_unavailable;
static u32 revoked_handle;
u32 mmio64_nvme_fat_shell_read_last_error(void) { return disk_error; }
u32 mmio64_nvme_rw_unavailable(void) { return disk_unavailable; }
u32 mmio64_nvme_fat_shell_read_file(const u8 *path, u32 path_bytes,
    u8 *destination, u32 capacity, u32 owner, u32 *bytes_read)
{
    (void)path; (void)path_bytes; (void)owner;
    if (disk_error != 0u) { *bytes_read = 0u; return 0u; }
    *bytes_read = auth64_cstr_length(disk_record, capacity);
    auth64_copy(destination, disk_record, *bytes_read);
    return 1u;
}
u32 capability64_revoke(u32 handle, u32 owner)
{
    if (owner != PRINCIPAL64_ID_CONSOLE_CLIENT) return 0u;
    revoked_handle = handle;
    return 1u;
}
#define CHECK(condition) do { if (!(condition)) { puts("FAIL: " #condition); ++failures; } } while (0)

static u32 parse(const char *record, u8 *value, u32 capacity, u32 *bytes)
{
    return auth64_find_line_value((const u8 *)record,
        auth64_cstr_length(record, AUTH64_RECORD_BYTES), "USER ", value, capacity, bytes);
}

int main(void)
{
    u8 value[8];
    u32 bytes;
    CHECK(parse("USER alice\n", value, sizeof(value), &bytes) == 1u && bytes == 5u);
    CHECK(parse("USER abcdefgh\n", value, sizeof(value), &bytes) == 0u);
    CHECK(parse("USER alice\nUSER bob\n", value, sizeof(value), &bytes) == 0u);
    CHECK(parse("USER \n", value, sizeof(value), &bytes) == 0u);
    CHECK(parse("USER alice\r\n", value, sizeof(value), &bytes) == 0u);
    CHECK(parse("USER alice\nUSER ", value, sizeof(value), &bytes) == 0u);
    CHECK(auth64_username_valid((const u8 *)"alice", 5u) == 1u);
    CHECK(auth64_username_valid((const u8 *)"alice\033", 6u) == 0u);

    /* Validate real record structure and the bounded cost, without running bcrypt. */
    static const char valid[] =
        "USER alice\nALG bcrypt-2b-v1\n"
        "HASH $2b$10$.....................................................\n"
        "HOME /HOME/LIMITLESS\nPROFILE local-console\n";
    static const char bad_cost[] =
        "USER alice\nALG bcrypt-2b-v1\n"
        "HASH $2b$31$.....................................................\n"
        "HOME /HOME/LIMITLESS\nPROFILE local-console\n";
    disk_record = valid;
    CHECK(auth64_load_user_record() == AUTH64_RECORD_LOADED);
    CHECK(auth64_bytes_equal(g_auth64_username, 5u, (const u8 *)"alice", 5u));
    CHECK(auth64_record_needs_upgrade() == 0u);
    g_auth64_password_hash[4] = '0'; g_auth64_password_hash[5] = '4';
    CHECK(auth64_record_needs_upgrade() == 1u);
    g_auth64_password_hash[4] = '1'; g_auth64_password_hash[5] = '2';
    auth64_copy(g_auth64_password_hash + AUTH64_BCRYPT_SALT_OFFSET,
        g_auth64_legacy_bcrypt_salt, sizeof(g_auth64_legacy_bcrypt_salt) - 1u);
    CHECK(auth64_record_needs_upgrade() == 0u);
    CHECK(auth64_load_user_record() == AUTH64_RECORD_LOADED);
    disk_record = bad_cost;
    CHECK(auth64_load_user_record() == AUTH64_RECORD_INVALID);
    CHECK(g_auth64_password_hash[4] == '1' && g_auth64_password_hash[5] == '0');
    disk_record = "USER alice\n";
    CHECK(auth64_load_user_record() == AUTH64_RECORD_INVALID);
    disk_error = MMIO64_NVME_FAT_SHELL_READ_ERROR_NOT_FOUND;
    CHECK(auth64_load_user_record() == AUTH64_RECORD_MISSING);
    disk_error = MMIO64_NVME_FAT_SHELL_READ_ERROR_READ_CHAIN;
    CHECK(auth64_load_user_record() == AUTH64_RECORD_INVALID);
    disk_error = MMIO64_NVME_FAT_SHELL_READ_ERROR_AUTHORITY;
    disk_unavailable = 1u;
    CHECK(auth64_load_user_record() == AUTH64_RECORD_UNAVAILABLE);

    g_auth64_keyboard_capture = 1u;
    g_auth64_line[0] = 's'; g_auth64_echo[0] = 's'; g_auth64_echo_shown[0] = 's';
    CHECK(auth64_finish_input(123u, 1u) == 1u);
    CHECK(revoked_handle == 123u && g_auth64_keyboard_capture == 0u);
    CHECK(g_auth64_line[0] == 0u && g_auth64_echo[0] == 0u && g_auth64_echo_shown[0] == 0u);
    if (failures == 0u) puts("Authentication record regression tests passed");
    return failures != 0u;
}

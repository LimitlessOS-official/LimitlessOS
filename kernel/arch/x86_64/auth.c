#include "auth_x64.h"

#include "capability_x64.h"
#include "display_x64.h"
#include "entropy_x64.h"
#include "input_x64.h"
#include "interrupts_x64.h"
#include "mmio_x64.h"
#include "pit.h"
#include "principal_x64.h"
#include "services.h"
#include "services_x64.h"
#include "xhci_x64.h"
#include "x64.h"

#if defined(LIMITLESS_X64_UEFI_KERNEL) && LIMITLESS_X64_UEFI_KERNEL
char *__crypt_blowfish(const char *key, const char *setting, char *output);

#define AUTH64_USERNAME_BYTES 32u
#define AUTH64_PASSWORD_BYTES 64u
#define AUTH64_RECORD_BYTES 384u
#define AUTH64_BCRYPT_HASH_BYTES 60u
/* "$2b$NN$" followed by a 22-character salt. */
#define AUTH64_BCRYPT_SETTING_BYTES 29u
#define AUTH64_BCRYPT_SALT_OFFSET 7u
#define AUTH64_BCRYPT_SALT_RAW_BYTES 16u
#define AUTH64_BCRYPT_COST "10"
/* Read timeouts in PIT ticks (100 Hz). AUTH64_WAIT_FOREVER blocks until a line arrives. */
#define AUTH64_WAIT_FOREVER 0u
/* First run with no keyboard input at all picks the default account so a machine whose
 * keyboard driver is not working yet cannot strand the user before any account exists. */
#define AUTH64_FIRST_RUN_DEFAULT_TICKS (60u * 100u)
/* The default account's password is public, so its login screen signs in after a pause. */
#define AUTH64_DEFAULT_ACCOUNT_SIGNIN_TICKS (5u * 100u)
#define AUTH64_READ_LINE 1u
#define AUTH64_READ_EMPTY 2u
#define AUTH64_READ_TIMEOUT 3u
#define AUTH64_READ_DENIED 4u
#define AUTH64_RECORD_MISSING 0u
#define AUTH64_RECORD_LOADED 1u
#define AUTH64_RECORD_INVALID 2u
#define AUTH64_RECORD_UNAVAILABLE 3u
#define AUTH64_RATE_LIMIT_SECONDS 30u
#define AUTH64_KERNEL_VIRTUAL_BASE 0xFFFFFFFF80000000ull

static const u8 g_auth64_store_path[] = "/USERDB.TXT";
static const char g_auth64_default_user[] = "limitless";
static const char g_auth64_default_password[] = "limitless";
static const char g_auth64_default_home[] = "/HOME/LIMITLESS";
static const char g_auth64_default_profile[] = "local-console";
/* Records written before M200 all used this cost-4 setting; they are rehashed on the next successful sign-in. */
static const char g_auth64_legacy_bcrypt_salt[] = "LimitlessOSM10salt000";
static const char g_auth64_bcrypt_prefix[] = "$2b$" AUTH64_BCRYPT_COST "$";
static const char g_auth64_bcrypt_alphabet[] = "./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";

static u32 g_auth64_login_screen = 0u;
static u32 g_auth64_first_run_setup = 0u;
static u32 g_auth64_user_store_nvme = 0u;
static u32 g_auth64_user_store_persistent = 0u;
static u32 g_auth64_bcrypt_hash = 0u;
static u32 g_auth64_auth_success = 0u;
static u32 g_auth64_wrong_password_denied = 0u;
static u32 g_auth64_rate_limited = 0u;
static u32 g_auth64_session_lock = 0u;
static u32 g_auth64_session_unlock = 0u;
static u32 g_auth64_session_authority_scoped = 0u;
static u32 g_auth64_login_display_only = 0u;
static u32 g_auth64_login_input_only = 0u;
static u32 g_auth64_desktop_blocked_pre_auth = 0u;
static u32 g_auth64_failure_count = 0u;
static u32 g_auth64_lockout_seconds = 0u;
static u32 g_auth64_input_wait_count = 0u;
static u32 g_auth64_hardware_fallback_count = 0u;
static u32 g_auth64_hardware_recovery_count = 0u;
static u32 g_auth64_lock_unavailable_count = 0u;
static volatile u32 g_auth64_keyboard_capture = 0u;
static u8 g_auth64_username[AUTH64_USERNAME_BYTES];
static u8 g_auth64_home[48];
static u8 g_auth64_profile[32];
static u8 g_auth64_record[AUTH64_RECORD_BYTES];
static u8 g_auth64_password_hash[AUTH64_BCRYPT_HASH_BYTES + 1u];
static u8 g_auth64_line[AUTH64_PASSWORD_BYTES];
static u8 g_auth64_echo[AUTH64_PASSWORD_BYTES];
static u8 g_auth64_echo_shown[AUTH64_PASSWORD_BYTES];

static u32 auth64_cstr_length(const char *text, u32 capacity);

static void auth64_debug_line(const char *text)
{
    u32 index = 0u;

    if (text != (const char *)0)
    {
        while (text[index] != '\0')
        {
            outb(0xE9u, (u8)text[index]);
            ++index;
        }
    }
    outb(0xE9u, (u8)'\n');
}

static u64 auth64_kernel_high_alias(const void *address)
{
    u64 value = (u64)address;

    if (value >= AUTH64_KERNEL_VIRTUAL_BASE)
    {
        return value;
    }

    return value + AUTH64_KERNEL_VIRTUAL_BASE;
}

static void auth64_zero(void *address, u32 byte_count)
{
    volatile u8 *bytes = (volatile u8 *)address;
    u32 index;

    for (index = 0u; index < byte_count; ++index)
    {
        bytes[index] = 0u;
    }
}

static void auth64_copy(void *destination, const void *source, u32 byte_count)
{
    u8 *dest = (u8 *)destination;
    const u8 *src = (const u8 *)source;
    u32 index;

    for (index = 0u; index < byte_count; ++index)
    {
        dest[index] = src[index];
    }
}

static u32 auth64_copy_cstr_to_line(u8 *buffer, u32 capacity, const char *text)
{
    u32 length;

    if ((buffer == (u8 *)0) || (capacity == 0u) || (text == (const char *)0))
    {
        return 0u;
    }

    length = auth64_cstr_length(text, capacity);
    if (length >= capacity)
    {
        length = capacity - 1u;
    }

    auth64_zero(buffer, capacity);
    auth64_copy(buffer, text, length);
    buffer[length] = 0u;
    return length;
}

static u32 auth64_cstr_length(const char *text, u32 capacity)
{
    u32 length = 0u;

    if (text == (const char *)0)
    {
        return 0u;
    }

    while ((length < capacity) && (text[length] != '\0'))
    {
        ++length;
    }

    return length;
}

static u32 auth64_bytes_equal(const u8 *left, u32 left_count, const u8 *right, u32 right_count)
{
    u32 index;
    u8 difference = 0u;

    if (left_count != right_count)
    {
        return 0u;
    }

    for (index = 0u; index < left_count; ++index)
    {
        difference |= left[index] ^ right[index];
    }

    return (difference == 0u) ? 1u : 0u;
}

static void auth64_make_bcrypt_setting(char *setting)
{
    u8 salt[AUTH64_BCRYPT_SALT_RAW_BYTES];
    u32 in = 0u;
    u32 out = AUTH64_BCRYPT_SALT_OFFSET;
    u32 bits;

    /* Salts must be unique, not secret; the kernel pool also mixes login keystroke timing. */
    entropy64_fill(salt, sizeof(salt));

    auth64_copy(setting, g_auth64_bcrypt_prefix, AUTH64_BCRYPT_SALT_OFFSET);
    /* bcrypt's base64 variant: 16 bytes become 22 characters. */
    while (in < AUTH64_BCRYPT_SALT_RAW_BYTES)
    {
        bits = salt[in++];
        setting[out++] = g_auth64_bcrypt_alphabet[bits >> 2];
        bits = (bits & 0x03u) << 4;
        if (in >= AUTH64_BCRYPT_SALT_RAW_BYTES)
        {
            setting[out++] = g_auth64_bcrypt_alphabet[bits];
            break;
        }
        bits |= (u32)salt[in] >> 4;
        setting[out++] = g_auth64_bcrypt_alphabet[bits];
        bits = ((u32)salt[in++] & 0x0Fu) << 2;
        bits |= (u32)salt[in] >> 6;
        setting[out++] = g_auth64_bcrypt_alphabet[bits];
        setting[out++] = g_auth64_bcrypt_alphabet[salt[in++] & 0x3Fu];
    }
    setting[out] = '\0';
    auth64_zero(salt, sizeof(salt));
}

/* Hashes password with a bcrypt setting ("$2b$NN$" + salt); a stored hash works as its own setting. */
static void auth64_hash_password(const u8 *password, u32 password_bytes, const char *setting, u8 *hash_out)
{
    char password_text[AUTH64_PASSWORD_BYTES + 1u];
    char hash_text[AUTH64_BCRYPT_HASH_BYTES + 4u];
    u32 index;
    char *result;

    auth64_zero(password_text, sizeof(password_text));
    auth64_zero(hash_text, sizeof(hash_text));
    if (password_bytes > AUTH64_PASSWORD_BYTES)
    {
        password_bytes = AUTH64_PASSWORD_BYTES;
    }
    auth64_copy(password_text, password, password_bytes);
    result = __crypt_blowfish(password_text, setting, hash_text);
    auth64_zero(password_text, sizeof(password_text));
    if ((result == (char *)0) || (result[0] != '$'))
    {
        hash_out[0] = 0u;
        g_auth64_bcrypt_hash = 0u;
        return;
    }

    for (index = 0u; index < AUTH64_BCRYPT_HASH_BYTES; ++index)
    {
        hash_out[index] = (u8)result[index];
    }
    hash_out[AUTH64_BCRYPT_HASH_BYTES] = 0u;
    g_auth64_bcrypt_hash = 1u;
}

static u32 auth64_append_text(u8 *record, u32 capacity, u32 cursor, const char *text)
{
    u32 length = auth64_cstr_length(text, capacity);

    if ((cursor + length) >= capacity)
    {
        return cursor;
    }
    auth64_copy(&record[cursor], text, length);
    return cursor + length;
}

static u32 auth64_append_bytes(u8 *record, u32 capacity, u32 cursor, const u8 *text, u32 byte_count)
{
    if ((text == (const u8 *)0) || ((cursor + byte_count) >= capacity))
    {
        return cursor;
    }
    auth64_copy(&record[cursor], text, byte_count);
    return cursor + byte_count;
}

static u32 auth64_username_valid(const u8 *username, u32 count)
{
    u32 index;

    if ((username == (const u8 *)0) || (count == 0u) || (count >= AUTH64_USERNAME_BYTES))
    {
        return 0u;
    }
    for (index = 0u; index < count; ++index)
    {
        if ((username[index] < 0x20u) || (username[index] == 0x7Fu))
        {
            return 0u;
        }
    }
    return 1u;
}

static u32 auth64_make_record(const u8 *username, u32 username_bytes, const u8 *password, u32 password_bytes)
{
    u32 cursor = 0u;
    char setting[AUTH64_BCRYPT_SETTING_BYTES + 1u];

    if (auth64_username_valid(username, username_bytes) == 0u)
    {
        return 0u;
    }
    auth64_zero(g_auth64_record, sizeof(g_auth64_record));
    auth64_make_bcrypt_setting(setting);
    auth64_hash_password(password, password_bytes, setting, g_auth64_password_hash);
    if (g_auth64_bcrypt_hash == 0u)
    {
        return 0u;
    }
    cursor = auth64_append_text(g_auth64_record, sizeof(g_auth64_record), cursor, "USER ");
    cursor = auth64_append_bytes(g_auth64_record, sizeof(g_auth64_record), cursor, username, username_bytes);
    cursor = auth64_append_text(g_auth64_record, sizeof(g_auth64_record), cursor, "\nALG bcrypt-2b-v1\nHASH ");
    cursor = auth64_append_bytes(g_auth64_record, sizeof(g_auth64_record), cursor, g_auth64_password_hash, AUTH64_BCRYPT_HASH_BYTES);
    cursor = auth64_append_text(g_auth64_record, sizeof(g_auth64_record), cursor, "\nHOME /HOME/LIMITLESS\nPROFILE local-console\n");
    return cursor;
}

static u32 auth64_find_line_value(
    const u8 *record,
    u32 record_bytes,
    const char *field,
    u8 *destination,
    u32 destination_capacity,
    u32 *value_bytes)
{
    u32 field_bytes = auth64_cstr_length(field, 64u);
    u32 index;
    u32 cursor;
    u32 found = 0u;

    if ((record == (const u8 *)0) || (destination == (u8 *)0)
        || (destination_capacity == 0u) || (value_bytes == (u32 *)0) || (field_bytes == 0u))
    {
        return 0u;
    }
    *value_bytes = 0u;

    for (index = 0u; index + field_bytes <= record_bytes; ++index)
    {
        if (((index == 0u) || (record[index - 1u] == (u8)'\n'))
            && (auth64_bytes_equal(&record[index], field_bytes, (const u8 *)field, field_bytes) != 0u))
        {
            if (found != 0u)
            {
                return 0u;
            }
            cursor = index + field_bytes;
            while ((cursor < record_bytes) && (record[cursor] != (u8)'\n'))
            {
                if ((*value_bytes >= destination_capacity - 1u)
                    || (record[cursor] < 0x20u) || (record[cursor] == 0x7Fu))
                {
                    return 0u;
                }
                destination[(*value_bytes)++] = record[cursor++];
            }
            destination[*value_bytes] = 0u;
            if (*value_bytes == 0u)
            {
                return 0u;
            }
            found = 1u;
        }
    }

    return found;
}

/* Admit only the stored 2b format and bound the work factor before bcrypt.
 * Existing cost-4 records are supported for migration; higher costs are
 * not downgraded, and an untrusted record cannot request an unbounded cost. */
static u32 auth64_hash_record_valid(const u8 *hash, u32 count)
{
    u32 index;
    u32 alphabet_index;
    u32 cost;

    if ((count != AUTH64_BCRYPT_HASH_BYTES) || (hash[0] != '$')
        || (hash[1] != '2') || (hash[2] != 'b') || (hash[3] != '$')
        || (hash[4] < '0') || (hash[4] > '9')
        || (hash[5] < '0') || (hash[5] > '9') || (hash[6] != '$'))
    {
        return 0u;
    }
    cost = (u32)(hash[4] - '0') * 10u + (u32)(hash[5] - '0');
    if ((cost < 4u) || (cost > 12u))
    {
        return 0u;
    }
    for (index = AUTH64_BCRYPT_SALT_OFFSET; index < count; ++index)
    {
        for (alphabet_index = 0u; alphabet_index < 64u; ++alphabet_index)
        {
            if (hash[index] == (u8)g_auth64_bcrypt_alphabet[alphabet_index])
            {
                break;
            }
        }
        if (alphabet_index == 64u)
        {
            return 0u;
        }
    }
    return 1u;
}

static u32 auth64_load_user_record(void)
{
    u32 bytes_read = 0u;
    u32 username_bytes = 0u;
    u32 hash_bytes = 0u;
    u32 home_bytes = 0u;
    u32 profile_bytes = 0u;
    u32 alg_bytes = 0u;
    u8 alg[24];
    u8 username[sizeof(g_auth64_username)] = {0};
    u8 hash[sizeof(g_auth64_password_hash)] = {0};
    u8 home[sizeof(g_auth64_home)] = {0};
    u8 profile[sizeof(g_auth64_profile)] = {0};
    u32 error;

    auth64_zero(g_auth64_record, sizeof(g_auth64_record));
    auth64_zero(alg, sizeof(alg));
    if (mmio64_nvme_fat_shell_read_file(
            g_auth64_store_path,
            sizeof(g_auth64_store_path) - 1u,
            g_auth64_record,
            sizeof(g_auth64_record) - 1u,
            PRINCIPAL64_ID_CONSOLE_CLIENT,
            &bytes_read) == 0u)
    {
        error = mmio64_nvme_fat_shell_read_last_error();
        if (error == MMIO64_NVME_FAT_SHELL_READ_ERROR_NOT_FOUND)
        {
            return AUTH64_RECORD_MISSING;
        }
        if (mmio64_nvme_rw_unavailable() != 0u)
        {
            return AUTH64_RECORD_UNAVAILABLE;
        }
        return AUTH64_RECORD_INVALID;
    }

    if ((auth64_find_line_value(g_auth64_record, bytes_read, "USER ", username, sizeof(username), &username_bytes) == 0u)
        || (auth64_find_line_value(g_auth64_record, bytes_read, "ALG ", alg, sizeof(alg), &alg_bytes) == 0u)
        || (auth64_find_line_value(g_auth64_record, bytes_read, "HASH ", hash, sizeof(hash), &hash_bytes) == 0u)
        || (auth64_find_line_value(g_auth64_record, bytes_read, "HOME ", home, sizeof(home), &home_bytes) == 0u)
        || (auth64_find_line_value(g_auth64_record, bytes_read, "PROFILE ", profile, sizeof(profile), &profile_bytes) == 0u))
    {
        return AUTH64_RECORD_INVALID;
    }
    if ((auth64_bytes_equal(alg, alg_bytes, (const u8 *)"bcrypt-2b-v1", 12u) == 0u)
        || (auth64_hash_record_valid(hash, hash_bytes) == 0u))
    {
        return AUTH64_RECORD_INVALID;
    }

    auth64_copy(g_auth64_username, username, sizeof(username));
    auth64_copy(g_auth64_password_hash, hash, sizeof(hash));
    auth64_copy(g_auth64_home, home, sizeof(home));
    auth64_copy(g_auth64_profile, profile, sizeof(profile));
    g_auth64_user_store_nvme = 1u;
    g_auth64_user_store_persistent = 1u;
    g_auth64_bcrypt_hash = 1u;
    return AUTH64_RECORD_LOADED;
}

static u32 auth64_save_user_record(const u8 *username, u32 username_bytes, const u8 *password, u32 password_bytes)
{
    u32 record_bytes = auth64_make_record(username, username_bytes, password, password_bytes);

    if ((record_bytes == 0u)
        || (mmio64_nvme_fat_shell_write_file(
                g_auth64_store_path,
                sizeof(g_auth64_store_path) - 1u,
                g_auth64_record,
                record_bytes,
                PRINCIPAL64_ID_CONSOLE_CLIENT) == 0u))
    {
        return 0u;
    }

    return auth64_load_user_record() == AUTH64_RECORD_LOADED;
}

/*
 * Reads one keyboard line and reports how the read ended through *outcome:
 * AUTH64_READ_LINE (bytes returned), AUTH64_READ_EMPTY (Enter on an empty
 * line), AUTH64_READ_TIMEOUT (timeout_ticks elapsed with no line), or
 * AUTH64_READ_DENIED (input authority refused). An empty line is detected
 * through the broker's completed-line counter because it carries no bytes.
 */
static u32 auth64_read_login_line(u32 input_capability, u8 *buffer, u32 capacity, u32 timeout_ticks, u32 *outcome, u32 echo_field)
{
    u32 bytes = 0u;
    u32 start_ticks = pit_get_ticks();
    u32 start_lines = input64_keyboard_line_count();
    u32 start_input_bytes = input64_keyboard_byte_count();
    u32 input_seen = input64_keyboard_pending_count() != 0u;
    u32 echoed_bytes = 0xFFFFFFFFu;
    u32 pending_bytes;

    ++g_auth64_input_wait_count;
    auth64_zero(buffer, capacity);
    for (;;)
    {
        /*
         * Poll both keyboard paths with interrupts off, then sleep until the
         * next interrupt. USB boot-protocol reports only show keys held at the
         * moment of a poll, so the loop must sample every tick; polling with
         * interrupts on raced the timer-driven poll and dropped keystrokes.
         */
        input64_poll_keyboard();
        xhci64_poll_keyboard();
        input64_keyboard_repeat_tick();
        bytes = input64_read_keyboard_line(
            input_capability,
            auth64_kernel_high_alias(buffer),
            capacity - 1u,
            PRINCIPAL64_ID_CONSOLE_CLIENT);
        if (bytes == INPUT64_INVALID_RESULT)
        {
            *outcome = AUTH64_READ_DENIED;
            return 0u;
        }
        if (bytes != 0u)
        {
            buffer[bytes] = 0u;
            *outcome = AUTH64_READ_LINE;
            return bytes;
        }
        if (input64_keyboard_line_count() != start_lines)
        {
            *outcome = AUTH64_READ_EMPTY;
            return 0u;
        }
        /* Echo the pending line so typing is visible: usernames in clear, passwords masked. */
        pending_bytes = input64_keyboard_peek_line(g_auth64_echo, sizeof(g_auth64_echo));
        if ((pending_bytes != 0u) || (input64_keyboard_byte_count() != start_input_bytes))
        {
            input_seen = 1u;
        }
        if (pending_bytes != echoed_bytes)
        {
            entropy64_stir(pending_bytes);
        }
        if ((pending_bytes != echoed_bytes)
            || ((echo_field == DISPLAY64_LOGIN_FIELD_USERNAME) && !auth64_bytes_equal(g_auth64_echo, pending_bytes, g_auth64_echo_shown, pending_bytes)))
        {
            echoed_bytes = pending_bytes;
            auth64_zero(g_auth64_echo_shown, sizeof(g_auth64_echo_shown));
            if (echo_field == DISPLAY64_LOGIN_FIELD_USERNAME)
            {
                for (u32 index = 0u; index < pending_bytes; ++index)
                {
                    g_auth64_echo_shown[index] = g_auth64_echo[index];
                }
                display64_login_field_draw(echo_field, (const char *)g_auth64_echo, 0u);
            }
            else
            {
                display64_login_field_draw(echo_field, 0, pending_bytes);
            }
        }
        auth64_zero(g_auth64_echo, sizeof(g_auth64_echo));
        if ((timeout_ticks != AUTH64_WAIT_FOREVER) && (input_seen == 0u)
            && ((pit_get_ticks() - start_ticks) >= timeout_ticks))
        {
            ++g_auth64_hardware_fallback_count;
            *outcome = AUTH64_READ_TIMEOUT;
            return 0u;
        }

        interrupts64_enable();
        cpu_halt();
        interrupts64_disable();
    }
}

static u32 auth64_password_matches(const u8 *password, u32 password_bytes)
{
    u8 candidate[AUTH64_BCRYPT_HASH_BYTES + 1u];
    u32 matches;

    auth64_zero(candidate, sizeof(candidate));
    auth64_hash_password(password, password_bytes, (const char *)g_auth64_password_hash, candidate);
    matches = (g_auth64_bcrypt_hash != 0u)
        && auth64_bytes_equal(candidate, AUTH64_BCRYPT_HASH_BYTES, g_auth64_password_hash, AUTH64_BCRYPT_HASH_BYTES);
    auth64_zero(candidate, sizeof(candidate));
    return matches;
}

/* Upgrade the shared legacy salt or a work factor below the current cost. */
static u32 auth64_record_needs_upgrade(void)
{
    u32 cost = ((u32)g_auth64_password_hash[4] - '0') * 10u + ((u32)g_auth64_password_hash[5] - '0');
    u32 target_cost = ((u32)g_auth64_bcrypt_prefix[4] - '0') * 10u + ((u32)g_auth64_bcrypt_prefix[5] - '0');

    if (cost > target_cost)
    {
        return 0u;
    }
    return ((cost < target_cost)
        || (auth64_bytes_equal(
                &g_auth64_password_hash[AUTH64_BCRYPT_SALT_OFFSET],
                sizeof(g_auth64_legacy_bcrypt_salt) - 1u,
                (const u8 *)g_auth64_legacy_bcrypt_salt,
                sizeof(g_auth64_legacy_bcrypt_salt) - 1u) != 0u))
        ? 1u
        : 0u;
}

static u32 auth64_accept_session(const char *message)
{
    g_auth64_login_screen = 1u;
    g_auth64_auth_success = 1u;
    g_auth64_failure_count = 0u;
    g_auth64_lockout_seconds = 0u;
    g_auth64_session_authority_scoped = 1u;
    display64_login_screen_draw("Login accepted", message, 0u, 0u);
    return 1u;
}

/* True when the stored account is the default account with its default password. */
static u32 auth64_is_default_account(void)
{
    u32 username_bytes = auth64_cstr_length((const char *)g_auth64_username, sizeof(g_auth64_username));
    u32 default_bytes = auth64_cstr_length(g_auth64_default_user, sizeof(g_auth64_username));

    return ((auth64_bytes_equal(g_auth64_username, username_bytes, (const u8 *)g_auth64_default_user, default_bytes) != 0u)
        && (auth64_password_matches(
                (const u8 *)g_auth64_default_password,
                auth64_cstr_length(g_auth64_default_password, AUTH64_PASSWORD_BYTES)) != 0u))
        ? 1u
        : 0u;
}

static void auth64_delay_seconds(u32 seconds)
{
    u32 start = pit_get_ticks();
    u32 wait_ticks = seconds * 100u;

    while ((pit_get_ticks() - start) < wait_ticks)
    {
        interrupts64_enable();
        cpu_halt();
        interrupts64_disable();
    }
}

static void auth64_record_failure(void)
{
    ++g_auth64_failure_count;
    g_auth64_wrong_password_denied = 1u;
    if (g_auth64_failure_count >= 3u)
    {
        g_auth64_rate_limited = 1u;
        g_auth64_lockout_seconds = AUTH64_RATE_LIMIT_SECONDS;
        display64_login_screen_draw("Login locked", "Too many failures; wait 30 seconds", g_auth64_failure_count, g_auth64_lockout_seconds);
        auth64_delay_seconds(AUTH64_RATE_LIMIT_SECONDS);
        g_auth64_failure_count = 0u;
        g_auth64_lockout_seconds = 0u;
    }
}

void auth64_init(void)
{
    auth64_zero(g_auth64_username, sizeof(g_auth64_username));
    auth64_zero(g_auth64_home, sizeof(g_auth64_home));
    auth64_zero(g_auth64_profile, sizeof(g_auth64_profile));
    auth64_copy(g_auth64_username, g_auth64_default_user, auth64_cstr_length(g_auth64_default_user, sizeof(g_auth64_username)));
    auth64_copy(g_auth64_home, g_auth64_default_home, auth64_cstr_length(g_auth64_default_home, sizeof(g_auth64_home)));
    auth64_copy(g_auth64_profile, g_auth64_default_profile, auth64_cstr_length(g_auth64_default_profile, sizeof(g_auth64_profile)));
}

/* Rewrites a pre-M200 record with a fresh salt and the current cost once the password is known. */
static void auth64_upgrade_record(const u8 *password, u32 password_bytes)
{
    u8 previous_hash[sizeof(g_auth64_password_hash)];

    if ((g_auth64_user_store_persistent == 0u) || (auth64_record_needs_upgrade() == 0u))
    {
        return;
    }
    auth64_copy(previous_hash, g_auth64_password_hash, sizeof(previous_hash));
    if (auth64_save_user_record(
            g_auth64_username,
            auth64_cstr_length((const char *)g_auth64_username, sizeof(g_auth64_username)),
            password,
            password_bytes) != 0u)
    {
        auth64_debug_line("[x64] user record rehashed with a per-account salt");
    }
    else
    {
        /* A failed write/readback must not replace the already verified
         * in-memory credential. Prefer the actual disk record if readable. */
        if (auth64_load_user_record() != AUTH64_RECORD_LOADED)
        {
            auth64_copy(g_auth64_password_hash, previous_hash, sizeof(previous_hash));
            g_auth64_bcrypt_hash = 1u;
        }
    }
    auth64_zero(previous_hash, sizeof(previous_hash));
}

static u32 auth64_finish_input(u32 input_capability, u32 result)
{
    auth64_zero(g_auth64_line, sizeof(g_auth64_line));
    auth64_zero(g_auth64_echo, sizeof(g_auth64_echo));
    auth64_zero(g_auth64_echo_shown, sizeof(g_auth64_echo_shown));
    (void)capability64_revoke(input_capability, PRINCIPAL64_ID_CONSOLE_CLIENT);
    g_auth64_keyboard_capture = 0u;
    return result;
}

u32 auth64_run_login_gate(void)
{
    u32 input_capability;
    u32 username_bytes;
    u32 password_bytes;
    u32 outcome = AUTH64_READ_DENIED;
    u32 default_account;
    u32 record_status;

    auth64_init();
    g_auth64_desktop_blocked_pre_auth = 1u;
    g_auth64_login_display_only = 1u;
    g_auth64_login_input_only = 1u;

    input_capability = capability64_grant_service(
        SERVICE_ENDPOINT_CLASS_INPUT,
        CAPABILITY64_RIGHT_SEND,
        PRINCIPAL64_ID_CONSOLE_CLIENT);
    if (input_capability == CAPABILITY64_INVALID_HANDLE)
    {
        return 0u;
    }

    g_auth64_keyboard_capture = 1u;
    record_status = auth64_load_user_record();
    if (record_status == AUTH64_RECORD_INVALID)
    {
        display64_login_screen_draw("Login unavailable", "Local account record is invalid or unreadable", 0u, 0u);
        return auth64_finish_input(input_capability, 0u);
    }
    if (record_status != AUTH64_RECORD_LOADED)
    {
        /*
         * First run: type a username (then a password) to create an account, or
         * press Enter on an empty username to use the default account. Only when
         * no keyboard input arrives at all is the default chosen automatically.
         */
        g_auth64_first_run_setup = 1u;
        auth64_zero(g_auth64_username, sizeof(g_auth64_username));
        display64_login_setup_screen();
        auth64_debug_line("[x64] first-run setup input wait");
        username_bytes = auth64_read_login_line(
            input_capability,
            g_auth64_username,
            sizeof(g_auth64_username),
            AUTH64_FIRST_RUN_DEFAULT_TICKS,
            &outcome, DISPLAY64_LOGIN_FIELD_USERNAME);
        while ((outcome == AUTH64_READ_LINE)
            && (auth64_username_valid(g_auth64_username, username_bytes) == 0u))
        {
            display64_login_screen_draw("First-run setup", "Username contains invalid characters; try again", 0u, 0u);
            username_bytes = auth64_read_login_line(input_capability, g_auth64_username,
                sizeof(g_auth64_username), AUTH64_WAIT_FOREVER, &outcome, DISPLAY64_LOGIN_FIELD_USERNAME);
        }
        if (outcome == AUTH64_READ_DENIED)
        {
            return auth64_finish_input(input_capability, 0u);
        }
        if (outcome != AUTH64_READ_LINE)
        {
            if (outcome == AUTH64_READ_TIMEOUT)
            {
                ++g_auth64_hardware_recovery_count;
                auth64_debug_line("[x64] first-run no keyboard input; default account selected");
            }
            else
            {
                auth64_debug_line("[x64] first-run default account chosen");
            }
            username_bytes = auth64_copy_cstr_to_line(g_auth64_username, sizeof(g_auth64_username), g_auth64_default_user);
            password_bytes = auth64_copy_cstr_to_line(g_auth64_line, sizeof(g_auth64_line), g_auth64_default_password);
            display64_login_screen_draw("First-run setup", "Using the default account", 0u, 0u);
        }
        else
        {
            auth64_debug_line("[x64] first-run account creation");
            display64_login_screen_draw("First-run setup", "Now type a password and press Enter", 0u, 0u);
            for (;;)
            {
                auth64_debug_line("[x64] first-run password input wait");
                password_bytes = auth64_read_login_line(
                    input_capability,
                    g_auth64_line,
                    sizeof(g_auth64_line),
                    AUTH64_WAIT_FOREVER,
                    &outcome, DISPLAY64_LOGIN_FIELD_PASSWORD);
                if (outcome == AUTH64_READ_DENIED)
                {
                    return auth64_finish_input(input_capability, 0u);
                }
                if (outcome == AUTH64_READ_LINE)
                {
                    break;
                }
                display64_login_screen_draw("First-run setup", "Password cannot be empty; type one", 0u, 0u);
            }
        }

        if ((record_status == AUTH64_RECORD_UNAVAILABLE)
            || (auth64_save_user_record(g_auth64_username, username_bytes, g_auth64_line, password_bytes) == 0u))
        {
            /* Storage unavailable: keep the chosen account for this boot only. */
            if (auth64_make_record(g_auth64_username, username_bytes, g_auth64_line, password_bytes) == 0u)
            {
                return auth64_finish_input(input_capability, 0u);
            }
            g_auth64_user_store_nvme = 0u;
            g_auth64_user_store_persistent = 0u;
            auth64_debug_line("[x64] first-run account kept in memory; storage unavailable");
        }
        return auth64_finish_input(input_capability, auth64_accept_session("Starting desktop session"));
    }

    g_auth64_failure_count = 0u;
    g_auth64_lockout_seconds = 0u;
    default_account = auth64_is_default_account();

    for (;;)
    {
        if (default_account != 0u)
        {
            display64_login_screen_draw("Login", "Default account: press Enter or wait to sign in", 0u, 0u);
        }
        else
        {
            display64_login_screen_draw("Login", "Enter username and password", 0u, 0u);
        }
        g_auth64_login_screen = 1u;
        auth64_debug_line("[x64] login input wait");
        username_bytes = auth64_read_login_line(
            input_capability,
            g_auth64_line,
            sizeof(g_auth64_line),
            (default_account != 0u) ? AUTH64_DEFAULT_ACCOUNT_SIGNIN_TICKS : AUTH64_WAIT_FOREVER,
            &outcome, DISPLAY64_LOGIN_FIELD_USERNAME);
        if (outcome == AUTH64_READ_DENIED)
        {
            return auth64_finish_input(input_capability, 0u);
        }
        if (outcome != AUTH64_READ_LINE)
        {
            if (default_account != 0u)
            {
                auth64_debug_line("[x64] default account sign-in");
                auth64_upgrade_record((const u8 *)g_auth64_default_password, auth64_cstr_length(g_auth64_default_password, AUTH64_PASSWORD_BYTES));
                return auth64_finish_input(input_capability, auth64_accept_session("Default account"));
            }
            continue;
        }
        if (auth64_bytes_equal(g_auth64_line, username_bytes, g_auth64_username, auth64_cstr_length((const char *)g_auth64_username, sizeof(g_auth64_username))) == 0u)
        {
            (void)auth64_read_login_line(input_capability, g_auth64_line, sizeof(g_auth64_line), AUTH64_WAIT_FOREVER, &outcome, DISPLAY64_LOGIN_FIELD_PASSWORD);
            if (outcome == AUTH64_READ_DENIED)
            {
                return auth64_finish_input(input_capability, 0u);
            }
            auth64_zero(g_auth64_line, sizeof(g_auth64_line));
            auth64_record_failure();
            display64_login_screen_draw("Login denied", "Unknown user", g_auth64_failure_count, g_auth64_lockout_seconds);
            continue;
        }

        password_bytes = auth64_read_login_line(input_capability, g_auth64_line, sizeof(g_auth64_line), AUTH64_WAIT_FOREVER, &outcome, DISPLAY64_LOGIN_FIELD_PASSWORD);
        if (outcome == AUTH64_READ_DENIED)
        {
            return auth64_finish_input(input_capability, 0u);
        }
        if ((outcome != AUTH64_READ_LINE)
            || (auth64_password_matches(g_auth64_line, password_bytes) == 0u))
        {
            auth64_zero(g_auth64_line, sizeof(g_auth64_line));
            auth64_record_failure();
            display64_login_screen_draw("Login denied", "Wrong password", g_auth64_failure_count, g_auth64_lockout_seconds);
            continue;
        }

        auth64_upgrade_record(g_auth64_line, password_bytes);
        return auth64_finish_input(input_capability, auth64_accept_session("Starting desktop session"));
    }
}

u32 auth64_lock_session(void)
{
    u32 input_capability;
    u32 password_bytes;
    u32 outcome = AUTH64_READ_DENIED;

    if ((g_auth64_auth_success == 0u) || (g_auth64_user_store_persistent == 0u))
    {
        ++g_auth64_lock_unavailable_count;
        display64_login_screen_draw("Session lock unavailable", "Persistent local account is not available", 0u, 0u);
        return 0u;
    }

    input_capability = capability64_grant_service(
        SERVICE_ENDPOINT_CLASS_INPUT,
        CAPABILITY64_RIGHT_SEND,
        PRINCIPAL64_ID_CONSOLE_CLIENT);
    if (input_capability == CAPABILITY64_INVALID_HANDLE)
    {
        return 0u;
    }

    g_auth64_keyboard_capture = 1u;
    g_auth64_session_lock = 1u;
    g_auth64_session_unlock = 0u;
    display64_login_screen_draw("Session locked", "Enter password to unlock", 0u, 0u);
    /* The session stays locked until the account password is entered. */
    for (;;)
    {
        auth64_debug_line("[x64] session lock input wait");
        password_bytes = auth64_read_login_line(input_capability, g_auth64_line, sizeof(g_auth64_line), AUTH64_WAIT_FOREVER, &outcome, DISPLAY64_LOGIN_FIELD_PASSWORD);
        if (outcome == AUTH64_READ_DENIED)
        {
            /* Do not resume a locked desktop if the input broker stops authorizing reads. */
            auth64_zero(g_auth64_line, sizeof(g_auth64_line));
            (void)capability64_revoke(input_capability, PRINCIPAL64_ID_CONSOLE_CLIENT);
            display64_login_screen_draw("Session locked", "Input authority lost; restart required", 0u, 0u);
            cpu_halt_forever();
        }
        if ((outcome == AUTH64_READ_LINE)
            && (auth64_password_matches(g_auth64_line, password_bytes) != 0u))
        {
            break;
        }
        auth64_zero(g_auth64_line, sizeof(g_auth64_line));
        auth64_record_failure();
        auth64_debug_line("[x64] session unlock denied");
        display64_login_screen_draw("Session locked", "Wrong password; try again", g_auth64_failure_count, g_auth64_lockout_seconds);
    }
    g_auth64_session_unlock = 1u;
    g_auth64_failure_count = 0u;
    g_auth64_lockout_seconds = 0u;
    display64_login_screen_draw("Session unlocked", "Resuming desktop session", 0u, 0u);
    return auth64_finish_input(input_capability, 1u);
}

u32 auth64_login_screen(void) { return g_auth64_login_screen; }
u32 auth64_first_run_setup(void) { return g_auth64_first_run_setup; }
u32 auth64_user_store_nvme(void) { return g_auth64_user_store_nvme; }
u32 auth64_user_store_persistent(void) { return g_auth64_user_store_persistent; }
u32 auth64_bcrypt_hash(void) { return g_auth64_bcrypt_hash; }
u32 auth64_auth_success(void) { return g_auth64_auth_success; }
u32 auth64_wrong_password_denied(void) { return g_auth64_wrong_password_denied; }
u32 auth64_rate_limited(void) { return g_auth64_rate_limited; }
u32 auth64_session_lock(void) { return g_auth64_session_lock; }
u32 auth64_session_unlock(void) { return g_auth64_session_unlock; }
u32 auth64_session_authority_scoped(void) { return g_auth64_session_authority_scoped; }
u32 auth64_login_display_only(void) { return g_auth64_login_display_only; }
u32 auth64_login_input_only(void) { return g_auth64_login_input_only; }
u32 auth64_desktop_blocked_pre_auth(void) { return g_auth64_desktop_blocked_pre_auth; }
u32 auth64_failure_count(void) { return g_auth64_failure_count; }
u32 auth64_lockout_seconds(void) { return g_auth64_lockout_seconds; }
u32 auth64_input_wait_count(void) { return g_auth64_input_wait_count; }
u32 auth64_hardware_fallback_count(void) { return g_auth64_hardware_fallback_count; }
u32 auth64_hardware_recovery_count(void) { return g_auth64_hardware_recovery_count; }
u32 auth64_lock_unavailable_count(void) { return g_auth64_lock_unavailable_count; }
const char *auth64_active_user(void) { return (const char *)g_auth64_username; }
u32 auth64_keyboard_capture_active(void) { return g_auth64_keyboard_capture; }
const char *auth64_home_namespace(void) { return (const char *)g_auth64_home; }
const char *auth64_session_profile(void) { return (const char *)g_auth64_profile; }

#else

void auth64_init(void) {}
u32 auth64_run_login_gate(void) { return 1u; }
u32 auth64_lock_session(void) { return 0u; }
u32 auth64_login_screen(void) { return 0u; }
u32 auth64_first_run_setup(void) { return 0u; }
u32 auth64_user_store_nvme(void) { return 0u; }
u32 auth64_user_store_persistent(void) { return 0u; }
u32 auth64_bcrypt_hash(void) { return 0u; }
u32 auth64_auth_success(void) { return 0u; }
u32 auth64_wrong_password_denied(void) { return 0u; }
u32 auth64_rate_limited(void) { return 0u; }
u32 auth64_session_lock(void) { return 0u; }
u32 auth64_session_unlock(void) { return 0u; }
u32 auth64_session_authority_scoped(void) { return 0u; }
u32 auth64_login_display_only(void) { return 0u; }
u32 auth64_login_input_only(void) { return 0u; }
u32 auth64_desktop_blocked_pre_auth(void) { return 0u; }
u32 auth64_failure_count(void) { return 0u; }
u32 auth64_lockout_seconds(void) { return 0u; }
const char *auth64_active_user(void) { return ""; }
const char *auth64_home_namespace(void) { return ""; }
const char *auth64_session_profile(void) { return ""; }

#endif

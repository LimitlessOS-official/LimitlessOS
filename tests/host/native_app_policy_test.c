/* Exercise the real scoped-app policy and resource lifecycle without a VM.
 * Only the broker calls are substituted; no security decisions are stubbed. */
#include "../../kernel/arch/x86_64/app_model.c"

extern int puts(const char *);
static u32 failures, close_calls, revoke_calls;
static u32 closed_handle, revoked[2];
#define CHECK(cond) do { if (!(cond)) { puts("FAIL: " #cond); ++failures; } } while (0)
#define OWNER PRINCIPAL64_ID_CONSOLE_CLIENT
#define RIGHTS (CAPABILITY64_RIGHT_SEND | CAPABILITY64_RIGHT_QUERY)
#define PACK(owner, value) (((u64)(owner) << 32) | (u32)(value))

u32 network_socket64_close(u32 handle, u32 owner)
{
    CHECK(owner == OWNER);
    closed_handle = handle;
    ++close_calls;
    return 1u;
}

u32 capability64_revoke(u32 handle, u32 owner)
{
    CHECK(owner == OWNER);
    if (revoke_calls < 2u) revoked[revoke_calls] = handle;
    ++revoke_calls;
    return 1u;
}

static void prepare(u32 mask)
{
    app_model64_init();
    g_native_app.state = APP64_NETHELLO_STATE_READY;
    g_native_app.flags = APP64_NETHELLO_FLAG_MAPPED;
    g_native_app.owner_id = OWNER;
    g_native_app.capability_mask = mask;
    CHECK(app_model64_begin_nethello_user() == 1u);
}

static void reject(u64 number, u64 a, u64 b, u64 c, u64 expected)
{
    u64 result = 0;
    CHECK(app_model64_syscall_allowed(number, a, b, c, &result) == 0u);
    CHECK(result == expected);
}

static void allow(u64 number, u64 a, u64 b, u64 c)
{
    u64 result = 0;
    CHECK(app_model64_syscall_allowed(number, a, b, c, &result) == 1u);
}

int main(void)
{
    const u64 stack = LAUNCH64_USER_STACK_TOP - 16u;
    prepare(APP64_NATIVE_CAPABILITY_CONSOLE | APP64_NATIVE_CAPABILITY_NETWORK);
    CHECK(app_model64_begin_nethello_user() == 0u);
    reject(X64_SYSCALL_GET_ARCH_BITS, 0, 0, 0, ~(u64)0);
    reject(X64_SYSCALL_VMA_DIAG_QUERY, 0, 0, 0, ~(u64)0);
    reject(X64_SYSCALL_SHELL_EXECUTE_LINE, 0, 0, 0, ~(u64)0);
    reject(X64_SYSCALL_CAP_DELEGATE, 1, RIGHTS, OWNER, ~(u64)0);
    reject(X64_SYSCALL_CAP_GRANT_SERVICE, SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS,
        PRINCIPAL64_ID_BLOCK_WORKER, CAPABILITY64_INVALID_HANDLE);
    reject(X64_SYSCALL_CAP_GRANT_SERVICE, SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS,
        PACK(1, OWNER), CAPABILITY64_INVALID_HANDLE);
    reject(X64_SYSCALL_CAP_GRANT_SERVICE, PACK(1, SERVICE_ENDPOINT_CLASS_CONSOLE),
        RIGHTS, OWNER, CAPABILITY64_INVALID_HANDLE);
    reject(X64_SYSCALL_CAP_GRANT_SERVICE, SERVICE_ENDPOINT_CLASS_CONSOLE,
        PACK(1, RIGHTS), OWNER, CAPABILITY64_INVALID_HANDLE);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_RAMFS, RIGHTS, OWNER) == 0u);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_BLOCK, RIGHTS, OWNER) == 0u);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_CONSOLE,
        CAPABILITY64_RIGHT_DELEGATE, OWNER) == 0u);
    allow(X64_SYSCALL_CAP_GRANT_SERVICE, SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS, OWNER);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS, OWNER) == 1u);
    app_model64_record_capability(SERVICE_ENDPOINT_CLASS_CONSOLE, CAPABILITY64_INVALID_HANDLE);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS, OWNER) == 1u);
    app_model64_record_capability(SERVICE_ENDPOINT_CLASS_CONSOLE, 100u);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_CONSOLE, RIGHTS, OWNER) == 0u);
    allow(X64_SYSCALL_CONSOLE_WRITE, 100, stack, PACK(OWNER, 16));
    reject(X64_SYSCALL_CONSOLE_WRITE, 99, stack, PACK(OWNER, 16), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, PACK(1, 100), stack, PACK(OWNER, 16), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, 100, stack, PACK(0, 16), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, 100, stack, PACK(OWNER, 17), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, 100, ~(u64)0, PACK(OWNER, 16), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, 100, LAUNCH64_USER_STACK_TOP - LAUNCH64_USER_STACK_BYTES - 1,
        PACK(OWNER, 1), CONSOLE64_INVALID_RESULT);
    reject(X64_SYSCALL_CONSOLE_WRITE, 100, LAUNCH64_USER_IMAGE_BASE, PACK(OWNER, 1), CONSOLE64_INVALID_RESULT);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_NETWORK, RIGHTS, OWNER) == 1u);
    app_model64_record_capability(SERVICE_ENDPOINT_CLASS_NETWORK, 200);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_NETWORK, RIGHTS, OWNER) == 0u);
    reject(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 100, 0, PACK(OWNER, 80), NETWORK_SOCKET64_INVALID_HANDLE);
    reject(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 200, PACK(1, 0), PACK(OWNER, 80), NETWORK_SOCKET64_INVALID_HANDLE);
    reject(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 200, 0, PACK(OWNER, 0x10050), NETWORK_SOCKET64_INVALID_HANDLE);
    allow(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 200, 0, PACK(OWNER, 80));
    app_model64_record_socket_open(300);
    reject(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 200, 0, PACK(OWNER, 80), NETWORK_SOCKET64_INVALID_HANDLE);
    reject(X64_SYSCALL_NET_SOCKET_RECV_STATUS, 299, 0, OWNER, 0);
    reject(X64_SYSCALL_NET_SOCKET_CLOSE, 300, 0, PACK(1, OWNER), 0);
    reject(X64_SYSCALL_NET_SOCKET_SEND, 300, 0, PACK(0, 16), 0);
    allow(X64_SYSCALL_NET_SOCKET_RECV_STATUS, 300, 0, OWNER);
    allow(X64_SYSCALL_NET_SOCKET_SEND, 300, 0, PACK(OWNER, 16));
    allow(X64_SYSCALL_NET_SOCKET_CLOSE, 300, 0, OWNER);
    app_model64_record_close(1);
    reject(X64_SYSCALL_NET_SOCKET_RECV_STATUS, 300, 0, OWNER, 0);
    CHECK(close_calls == 0u);
    allow(X64_SYSCALL_NET_SOCKET_OPEN_TCP, 200, 0, PACK(OWNER, 80));
    app_model64_record_socket_open(301);
    app_model64_end_nethello_user();
    CHECK(close_calls == 1u && closed_handle == 301u);
    CHECK(revoke_calls == 2u && revoked[0] == 200u && revoked[1] == 100u);
    CHECK(app_model64_nethello_socket_closed() == 1u);
    app_model64_end_nethello_user();
    CHECK(close_calls == 1u && revoke_calls == 2u);
    allow(X64_SYSCALL_GET_ARCH_BITS, 0, 0, 0); /* trusted bootstrap unchanged */

    prepare(APP64_NATIVE_CAPABILITY_CONSOLE | APP64_NATIVE_CAPABILITY_FILESYSTEM
        | APP64_NATIVE_CAPABILITY_STORAGE);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_NETWORK, RIGHTS, OWNER) == 0u);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_RAMFS, RIGHTS, OWNER) == 0u);
    CHECK(app_model64_capability_request_allowed(SERVICE_ENDPOINT_CLASS_BLOCK, RIGHTS, OWNER) == 0u);
    app_model64_end_nethello_user();
    CHECK(close_calls == 1u && revoke_calls == 2u);
    if (failures == 0u) puts("Native app policy regression tests passed");
    return failures != 0u;
}

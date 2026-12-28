/* Host regression tests for the actual capability broker, with deterministic
 * clock and service registry stand-ins. No privileged instructions are run. */
#include "capability_x64.h"
#include "launch_x64.h"
#include "pit.h"
#include "services.h"
#include "services_x64.h"
#if defined(LIMITLESS_X64_UEFI_KERNEL)
#include "persona_x64.h"
#include "persona_audit_x64.h"
#include "process_x64.h"
#endif

extern int puts(const char *);
static u32 ticks, generation = 1u, token = 1u;
static u32 failures;
#define CHECK(condition) do { if (!(condition)) { puts("FAIL: " #condition); ++failures; } } while (0)

u32 pit_get_ticks(void) { return ticks; }
u32 services64_resolve_endpoint_class(u32 c) { return c == SERVICE_ENDPOINT_CLASS_CONSOLE ? 4u : 0xFFFFFFFFu; }
u32 services64_endpoint_is_delegable(u32 e) { return e == 4u; }
u32 launch64_manifest_by_endpoint_class(u32 c) { return c == SERVICE_ENDPOINT_CLASS_CONSOLE ? 0u : LAUNCH64_INVALID_MANIFEST; }
u32 launch64_manifest_runtime_generation(u32 i) { (void)i; return generation; }
u32 launch64_manifest_runtime_token(u32 i) { (void)i; return token; }
u32 launch64_manifest_accepts_runtime_token(u32 i, u32 t) { (void)i; return t == token; }
#if defined(LIMITLESS_X64_UEFI_KERNEL)
u32 process64_principal(u32 pid) { return pid; }
u32 process64_pid_for_principal(u32 owner) { return owner; }
u32 persona64_type(u32 pid) { (void)pid; return PERSONA64_TYPE_LINUX_ELF; }
u32 persona64_capability_mask(u32 pid) { (void)pid; return 2u; }
u32 persona_audit64_record(u32 pid, u8 type, u16 code, u32 result, u64 rip)
{
    (void)pid; (void)type; (void)code; (void)result; (void)rip; return 1u;
}
#endif

static u32 grant(void)
{
    return capability64_grant_service(SERVICE_ENDPOINT_CLASS_CONSOLE,
        CAPABILITY64_RIGHT_SEND | CAPABILITY64_RIGHT_DELEGATE, CAPABILITY64_OWNER_CONSOLE_CLIENT);
}

static u32 delegate(u32 handle)
{
    return capability64_delegate(handle, CAPABILITY64_RIGHT_SEND,
        CAPABILITY64_CONTEXT(CAPABILITY64_OWNER_CONSOLE_CLIENT, CAPABILITY64_OWNER_CONSOLE_WORKER));
}

static u32 route(u32 handle)
{
    return capability64_route(handle, CAPABILITY64_RIGHT_SEND, CAPABILITY64_OWNER_CONSOLE_WORKER);
}

int main(void)
{
    u32 parent, child, persistent, index;
    capability64_init();
    ticks = 100u;
    parent = grant();
    child = delegate(parent);
    CHECK(route(child) == 4u);
    CHECK(capability64_route(child, CAPABILITY64_RIGHT_SEND, CAPABILITY64_OWNER_CONSOLE_CLIENT) == 0xFFFFFFFFu);
    ticks += CAPABILITY64_DELEGATE_LEASE_TICKS;
    CHECK(route(child) == 0xFFFFFFFFu);

    /* A deadline equal to the permanent sentinel is still a finite lease. */
    capability64_init();
    ticks = 0xFFFFFFFFu - CAPABILITY64_DELEGATE_LEASE_TICKS;
    parent = grant();
    child = delegate(parent);
    CHECK(route(child) == 4u);
    ticks += CAPABILITY64_DELEGATE_LEASE_TICKS;
    CHECK(route(child) == 0xFFFFFFFFu);

    /* Wrap-around must not expire the lease before its two ticks have elapsed. */
    capability64_init();
    ticks = 0xFFFFFFFFu;
    parent = grant();
    child = delegate(parent);
    CHECK(route(child) == 4u);
    ++ticks;
    CHECK(route(child) == 4u);
    ++ticks;
    CHECK(route(child) == 0xFFFFFFFFu);

    /* Unobserved expired leases must not exhaust the fixed-size table. */
    capability64_init();
    ticks = 100u;
    parent = grant();
    for (index = 0u; index < 128u; ++index)
    {
        child = delegate(parent);
        if (child == CAPABILITY64_INVALID_HANDLE) { CHECK(child != CAPABILITY64_INVALID_HANDLE); break; }
        ticks += CAPABILITY64_DELEGATE_LEASE_TICKS;
    }
    CHECK(capability64_live_count() == 1u);

    /* A restarted endpoint must not issue a new child from its stale grant. */
    capability64_init();
    parent = grant();
    ++generation; ++token;
    CHECK(delegate(parent) == CAPABILITY64_INVALID_HANDLE);

    capability64_init();
    parent = grant();
    persistent = capability64_delegate_persistent(parent, CAPABILITY64_RIGHT_SEND,
        CAPABILITY64_CONTEXT(CAPABILITY64_OWNER_CONSOLE_CLIENT, CAPABILITY64_OWNER_CONSOLE_WORKER));
    ticks += 100000u;
    CHECK(route(persistent) == 4u);
    CHECK(capability64_revoke(parent, CAPABILITY64_OWNER_CONSOLE_CLIENT) == 1u);
    CHECK(route(persistent) == 0xFFFFFFFFu);
    CHECK(capability64_cascade_revoke_count() == 1u);

    if (failures == 0u) puts("Capability regression tests passed");
    return failures != 0u;
}

/* Exercise the actual native descriptor parser against the build format. */
#include "../../kernel/arch/x86_64/app_model.c"

extern int puts(const char *);
static u32 failures;
#define CHECK(cond) do { if (!(cond)) { puts("FAIL: " #cond); ++failures; } } while (0)
#define HEAD "20\n96\n2\n1\nnethello - print and open a brokered socket\nnetwork\n"
#define NAME_BINARY "name=NETHELLO\nbinary=NETHELLO.BIN\n"
#define RESULTS "entry-result=0x4E484530\nsuccess-result=0x4E484531\n"
#define META HEAD NAME_BINARY "payload-slot=13\n" RESULTS
#define VALID META "capabilities=console,network\n"
#define PARSE(text) parse((const u8 *)(text), (u32)sizeof(text) - 1u)

static u32 parse(const u8 *descriptor, u32 bytes)
{
    app_model64_init();
    return app_model64_parse_native_descriptor(
        (const u8 *)"NETHELLO", 8u, descriptor, bytes);
}

int main(void)
{
    CHECK(PARSE(VALID) == 1u);
    CHECK(g_native_app.executable_id == 20u);
    CHECK(g_native_app.authority_mask == 96u);
    CHECK(g_native_app.payload_slot == 13u);
    CHECK(g_native_app.entry_result == APP64_NETHELLO_ENTRY_RESULT);
    CHECK(g_native_app.success_result == APP64_NETHELLO_RESULT);
    CHECK(g_native_app.capability_mask == (APP64_NATIVE_CAPABILITY_CONSOLE | APP64_NATIVE_CAPABILITY_NETWORK));
    CHECK(g_native_app.binary_path_verified == 1u);
    CHECK(PARSE("20\r\n96\r\n2\r\n1\r\nusage\r\nnetwork\r\n"
        "name=nethello\r\nbinary=nethello.bin\r\npayload-slot=0xD\r\n"
        "entry-result=0x4E484530\r\nsuccess-result=0x4E484531\r\n"
        "capabilities= console, NETWORK") == 1u);

    CHECK(PARSE("4294967316\n96\n2\n1\nusage\nnetwork\n"
        NAME_BINARY "payload-slot=13\n" RESULTS "capabilities=console,network\n") == 0u);
    CHECK(PARSE("2\r0\n96\n2\n1\nusage\nnetwork\n"
        NAME_BINARY "payload-slot=13\n" RESULTS "capabilities=console,network\n") == 0u);
    CHECK(PARSE("0x14\n96\n2\n1\nusage\nnetwork\n"
        NAME_BINARY "payload-slot=13\n" RESULTS "capabilities=console,network\n") == 0u);
    CHECK(PARSE(HEAD NAME_BINARY "payload-slot=4294967309\n"
        RESULTS "capabilities=console,network\n") == 0u);
    CHECK(PARSE(HEAD NAME_BINARY "payload-slot=0x10000000D\n"
        RESULTS "capabilities=console,network\n") == 0u);
    CHECK(PARSE(HEAD NAME_BINARY "payload-slot=13\n"
        "entry-result=0x14E484530\nsuccess-result=0x4E484531\ncapabilities=console\n") == 0u);
    CHECK(PARSE(VALID "payload-slot=13\n") == 0u);
    CHECK(PARSE(VALID "NAME=NETHELLO\n") == 0u);
    CHECK(PARSE(VALID "binary=NETHELLO.BIN\n") == 0u);
    CHECK(PARSE(VALID "entry-result=0x4E484530\n") == 0u);
    CHECK(PARSE(VALID "success-result=0x4E484531\n") == 0u);
    CHECK(PARSE(VALID "capabilities=console\n") == 0u);
    CHECK(PARSE(VALID "unknown=ignored\n") == 0u);
    CHECK(PARSE(VALID "name=\n") == 0u);
    CHECK(PARSE(VALID "\n") == 0u);
    CHECK(PARSE(VALID "\0") == 0u);
    CHECK(PARSE(META "capabilities=console,network,console\n") == 0u);
    CHECK(PARSE(META "capabilities=console,unknown\n") == 0u);
    CHECK(PARSE(META "capabilities=console,,network\n") == 0u);
    CHECK(PARSE(META "capabilities=console,network,\n") == 0u);
    CHECK(PARSE(META "capabilities=console,network, \n") == 0u);
    CHECK(PARSE(META "capabilities=console,ramfs,filesystem\n") == 0u);
    CHECK(PARSE(META "capabilities=\n") == 0u);
    CHECK(PARSE(META) == 0u);
    CHECK(PARSE(HEAD "name=OTHER\nbinary=NETHELLO.BIN\n"
        "payload-slot=13\n" RESULTS "capabilities=console\n") == 0u);
    CHECK(PARSE("20\n32\n2\n1\nusage\nnetwork\n"
        NAME_BINARY "payload-slot=13\n" RESULTS "capabilities=console\n") == 0u);
    CHECK(parse((const u8 *)VALID, APP64_NATIVE_DESCRIPTOR_BYTES + 1u) == 0u);

    u32 value = 0u;
    CHECK(app_model64_parse_u32_span((const u8 *)"4294967295", 0u, 10u, 0u, &value) == 1u
        && value == 0xFFFFFFFFu);
    CHECK(app_model64_parse_u32_span((const u8 *)"0xFFFFFFFF", 0u, 10u, 1u, &value) == 1u
        && value == 0xFFFFFFFFu);
    CHECK(app_model64_parse_u32_span((const u8 *)"4294967296", 0u, 10u, 0u, &value) == 0u);
    CHECK(app_model64_parse_u32_span((const u8 *)"0x100000000", 0u, 11u, 1u, &value) == 0u);
    if (failures == 0u) puts("Native app descriptor regression tests passed");
    return failures != 0u;
}

/* Imported Tier 0 consumer. The test driver supplies the unparsed argument tail. */
#include <impossible/base.h>
#include <impossible/thread.h>

int im_main(void) {
    const wchar_t *tail = im_command_line();
    if (!tail) return 1;
    if (im_has_argument(L"--claim") || im_has_argument(L"--check")) {
        im_instance *claim = NULL, *other = NULL;
        const wchar_t *name = tail[7] ? tail + 8 : L"";
        im_instance_result result = im_instance_acquire(name, &claim);
        if (result == IM_INSTANCE_BUSY) return claim ? 2 : 10;
        if (result == IM_INSTANCE_ERROR) return claim ? 3 : 11;
        if (result != IM_INSTANCE_ACQUIRED || !claim) return 4;
        if (im_instance_acquire(name, &other) != IM_INSTANCE_BUSY || other) return 5;
        if (im_instance_acquire(L"bad\\name", &other) != IM_INSTANCE_ERROR || other) return 6;
        if (!im_print("held\n")) return 7;
        im_calendar_time now;
        if (!im_local_time(&now)) return 8;
        if (im_has_argument(L"--claim")) im_thread_sleep_ms(10000);
        if (!im_instance_release(claim)) return 12;
        return 0;
    }
    static const char hex[] = "0123456789abcdef";
    char encoded[257];
    while (*tail) {
        int n = 0;
        while (*tail && n < 256) {
            unsigned unit = *tail++;
            for (int shift = 12; shift >= 0; shift -= 4) encoded[n++] = hex[(unit >> shift) & 15];
        }
        encoded[n] = 0;
        if (!im_print(encoded)) return 13;
    }
    return 0;
}

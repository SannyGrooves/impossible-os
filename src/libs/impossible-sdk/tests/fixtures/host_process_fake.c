/* Run the imported process consumer on Linux with two simulated Windows sessions.
   The driver controls scheduling at the point where the first process is holding a claim. */
#include <impossible/thread.h>
#include <string.h>

struct im_instance {
    wchar_t name[240];
    unsigned session;
    bool held;
};

static im_instance claims[4];
static unsigned session;
static bool fail_acquire, fail_release, raced;
static const wchar_t *tail;
static char output[128];

const wchar_t *im_command_line(void) {
    return tail;
}

bool im_has_argument(const wchar_t *argument) {
    /* The driver uses only the consumer's two unquoted mode flags. */
    size_t i = 0;
    while (argument[i] && argument[i] == tail[i]) ++i;
    return i && !argument[i] && (!tail[i] || tail[i] == L' ');
}

im_instance_result im_instance_acquire(const wchar_t *name, im_instance **out) {
    if (!out || !name || !*name || fail_acquire) return IM_INSTANCE_ERROR;
    size_t n = 0;
    while (name[n]) {
        if (n == 239 || name[n] == L'\\') return IM_INSTANCE_ERROR;
        ++n;
    }
    size_t bytes = (n + 1) * sizeof *name;
    im_instance *slot = NULL;
    for (size_t i = 0; i < sizeof claims / sizeof *claims; ++i) {
        im_instance *entry = &claims[i];
        if (!entry->held) slot = entry;
        else if (entry->session == session && !memcmp(entry->name, name, bytes)) return IM_INSTANCE_BUSY;
    }
    if (!slot) return IM_INSTANCE_ERROR;
    memcpy(slot->name, name, bytes);
    slot->session = session;
    slot->held = true;
    *out = slot;
    return IM_INSTANCE_ACQUIRED;
}

bool im_instance_release(im_instance *claim) {
    if (!claim || !claim->held || claim->session != session || fail_release) return false;
    claim->held = false;
    return true;
}

bool im_print(const char *text) {
    if (strlen(text) >= sizeof output) return false;
    strcpy(output, text);
    return true;
}

bool im_local_time(im_calendar_time *out) {
    if (!out) return false;
    *out = (im_calendar_time){2026, 12, 20, 23, 59, 59, 999};
    return true;
}

void im_thread_sleep_ms(uint32_t milliseconds) {
    im_instance *other = NULL;
    if (!milliseconds || im_instance_acquire(L"Clock", &other) != IM_INSTANCE_BUSY || other) return;
    ++session;
    raced = im_instance_acquire(L"Clock", &other) == IM_INSTANCE_ACQUIRED && im_instance_release(other);
    --session;
}

int main(void) {
    tail = L"\"x\"\t\U0001F41F ";
    if (im_main() || strcmp(output, "0022007800220009d83ddc1f0020") || im_command_line() != tail) return 21;
    tail = L"--claim Clock";
    if (im_main() || !raced || strcmp(output, "held\n")) return 22;
    tail = L"--check Clock";
    fail_acquire = true;
    if (im_main() != 11) return 23;
    fail_acquire = false;
    if (im_main()) return 24;
    im_instance *first = NULL, *other = NULL;
    if (im_instance_acquire(L"Clock", &first) != IM_INSTANCE_ACQUIRED ||
        im_instance_acquire(L"clock", &other) != IM_INSTANCE_ACQUIRED || !im_instance_release(other)) return 25;
    fail_release = true;
    if (im_instance_release(first) || im_main() != 10) return 26;
    fail_release = false;
    if (!im_instance_release(first) || im_main()) return 27;
    return 0;
}

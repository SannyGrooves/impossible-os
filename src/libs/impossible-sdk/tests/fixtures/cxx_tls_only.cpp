/* TLS-only normal exit fixture for D09 T01 §7: zero static destructors, zero atexit handlers.
   Verifies normal exit (return and std::exit) explicitly drains main-thread thread_local
   destructors before ExitProcess (where post-ExitProcess FLS callbacks are suppressed). */
#include <impossible/base.h>
#include <impossible/file.h>
#include <cstdlib>

struct TlsOnly {
    int armed;
    TlsOnly() : armed(0) {}
    ~TlsOnly() {
        if (armed) {
            const char m[] = "TLS_ONLY_OK\n";
            (void)im_write("tls_only.log", m, sizeof(m) - 1u, true, "to");
        }
    }
};

static thread_local TlsOnly g_only;

extern "C" int im_main(void) {
    g_only.armed = 1;
    if (im_has_argument(L"--std-exit")) {
        std::exit(5);
    }
    return 3;
}

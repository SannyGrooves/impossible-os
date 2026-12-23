/* ============================================================================
 * setup.c -- first-boot setup (setup.exe)
 *
 * Applies the customization an ISO profile baked into the image, once, on the
 * first boot of an installed system, and installs the profile's apps silently.
 * cmd.exe runs `setup.exe /firstboot` as it starts; with no plan, or with the
 * plan already applied, it returns at once and prints nothing.
 *
 * The plan is C:\Impossible\Setup\setup.ini, written by the ISO Studio
 * (tools/iso-studio/iso_profile.py). One command per line, fields split by '|':
 *
 *   version 1
 *   reg  <ROOT>|<key path>|<value name>|<sz|expand_sz|dword|qword>|<data>
 *   run  <image path>|<arguments>|<label>
 *   defer <file path>|<reason>|<label>
 *   reboot
 *
 * ROOT is HKLM, HKCU, HKU or HKCR. A `reg` line sets one value through
 * NtCreateKey + NtSetValueKey. A `run` line starts one installer and waits for
 * it; a .bat or .cmd file runs as `cmd.exe /c <file> <args>`. Arguments split
 * at spaces, and "..." keeps spaces inside one argument. Exit code 0 is
 * success, and so are 3010 and 1641 (installed, restart needed). A `defer` line
 * is an installer this system cannot run yet (a PowerShell script, an MSI
 * package): it is recorded, never dropped, so a later host can pick it up.
 * `reboot` restarts once at the end, after anything was applied, so settings
 * read at boot (theme, environment, power buttons) take effect. It is skipped
 * when C: is read-only (booted from a CD): nothing written there survives the
 * restart, the Done key included, so the system would set up and restart
 * forever.
 *
 * `setup /status` prints what the last run did with each app.
 *
 * Progress and results go to the console and to
 * HKLM\SOFTWARE\Impossible\Setup (State, Applied, Installed, Failed, Deferred,
 * and Items\<n> with Label, Command, Status and Result). The key
 * HKLM\SOFTWARE\Impossible\Setup\Done marks the plan applied: it is created
 * only after every line ran, so a boot cut short runs the plan again.
 *
 * The kernel registry keeps names, paths and REG_SZ data as narrow strings
 * (nt_registry.c reads UNICODE_STRING.Buffer as NUL-terminated text), so they
 * are passed that way here.
 * ============================================================================ */

#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "ctype.h"
#include "syscall.h"
#include "ntsys.h"
#include "ureg.h"

#define SETUP_PLAN      "C:\\Impossible\\Setup\\setup.ini"
#define SETUP_KEY       "\\Registry\\Machine\\SOFTWARE\\Impossible\\Setup"
#define SETUP_DONE_KEY  SETUP_KEY "\\Done"
#define PLAN_MAX        65536
#define LINE_FIELDS     6
#define PATH_MAX_LEN    512
#define ARGV_MAX        26      /* 24 for the installer, 2 for `cmd.exe /c` */

/* Installer results. The two "installed, restart needed" codes are the ones
 * Windows Installer defines and NSIS, Inno Setup and WiX bundles return. */
#define SETUP_BAD_ARGS          (-2)
#define EXIT_REBOOT_INITIATED   1641
#define EXIT_REBOOT_REQUIRED    3010

#define REG_SZ          1
#define REG_EXPAND_SZ   2
#define REG_DWORD       4
#define REG_QWORD       11
#define KEY_ALL_ACCESS  0xF003Fu

/* Mirrors of the kernel's layouts (include/kernel/ob/peb.h, nt/nt_types.h). */
typedef struct {
    unsigned short     Length;
    unsigned short     MaximumLength;
    unsigned int       pad;
    const char        *Buffer;
} setup_ustr_t;

typedef struct {
    unsigned long long Length;
    int                RootDirectory;     /* HANDLE is 32 bits (ob/handle_table.h) */
    unsigned int       pad1;
    setup_ustr_t      *ObjectName;
    unsigned int       Attributes;
    unsigned int       pad2;
    void              *SecurityDescriptor;
    void              *SecurityQualityOfService;
} setup_oa_t;

static char plan[PLAN_MAX + 1];

static void ustr_init(setup_ustr_t *u, const char *s)
{
    size_t n = strlen(s);
    u->Length = (unsigned short)(n > 0xFFFE ? 0xFFFE : n);
    u->MaximumLength = (unsigned short)(u->Length + 1);
    u->pad = 0;
    u->Buffer = s;
}

/* NtCreateKey or NtOpenKey on an NT path; 0 and *key on success, else the NTSTATUS.
 * The service writes a 32-bit HANDLE; it is passed back sign-extended, as the
 * kernel's own callers do (a key handle is the low half of a kernel address in
 * the top 2 GiB, so the sign extension restores it). */
static unsigned long long key_open(const char *nt_path, int create, unsigned long long *key)
{
    setup_ustr_t name;
    setup_oa_t oa;
    unsigned int disp = 0;
    int handle = -1;
    unsigned long long st;

    ustr_init(&name, nt_path);
    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.RootDirectory = -1;
    oa.ObjectName = &name;
    *key = 0;
    if (create)
        st = nt_syscall(SSDT_NtCreateKey, NT_ARG(&handle), KEY_ALL_ACCESS, NT_ARG(&oa), 0, 0, 0,
                        NT_ARG(&disp));
    else
        st = nt_syscall(SSDT_NtOpenKey, NT_ARG(&handle), KEY_ALL_ACCESS, NT_ARG(&oa));
    if (st == 0)
        *key = (unsigned long long)(long long)handle;
    return st;
}

static void key_close(unsigned long long key)
{
    if (key)
        (void)nt_syscall(SSDT_NtClose, key);
}

static unsigned long long value_set(unsigned long long key, const char *name, unsigned int type,
                                    const void *data, unsigned int size)
{
    setup_ustr_t vname;
    ustr_init(&vname, name);
    return nt_syscall(SSDT_NtSetValueKey, key, NT_ARG(&vname), 0, type, NT_ARG(data), size);
}

static void value_set_sz(unsigned long long key, const char *name, const char *s)
{
    (void)value_set(key, name, REG_SZ, s, (unsigned int)strlen(s) + 1);
}

static void value_set_dword(unsigned long long key, const char *name, unsigned int v)
{
    (void)value_set(key, name, REG_DWORD, &v, sizeof(v));
}

/* ROOT -> the NT namespace prefix the kernel resolves (nt_reg_resolve_path). */
static const char *root_prefix(const char *root)
{
    if (strcmp(root, "HKLM") == 0) return "\\Registry\\Machine\\";
    if (strcmp(root, "HKCU") == 0) return "\\Registry\\User\\Default\\";
    if (strcmp(root, "HKU") == 0)  return "\\Registry\\User\\";
    if (strcmp(root, "HKCR") == 0) return "\\Registry\\Machine\\SOFTWARE\\Classes\\";
    return (const char *)0;
}

/* Decimal or 0x hex; returns 0 when the text is not a whole number. */
static int parse_u64(const char *s, unsigned long long *out)
{
    unsigned long long v = 0;
    int base = 10, any = 0;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    for (; *s; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (base == 16 && *s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (base == 16 && *s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return 0;
        v = v * (unsigned long long)base + (unsigned long long)d;
        any = 1;
    }
    *out = v;
    return any;
}

/* Split `s` at '|' into at most LINE_FIELDS fields, in place. */
static int split_fields(char *s, char **f)
{
    int n = 0;
    f[n++] = s;
    for (; *s; s++) {
        if (*s == '|') {
            *s = '\0';
            if (n == LINE_FIELDS)
                return -1;
            f[n++] = s + 1;
        }
    }
    return n;
}

static int apply_reg(char *args)
{
    char *f[LINE_FIELDS];
    char path[PATH_MAX_LEN];
    const char *prefix;
    unsigned long long key, num, st;
    int n = split_fields(args, f);

    if (n != 5 || !(prefix = root_prefix(f[0]))) {
        printf("[setup] reg: malformed line\n");
        return -1;
    }
    if (strlen(prefix) + strlen(f[1]) + 1 > sizeof(path)) {
        printf("[setup] reg: key path too long\n");
        return -1;
    }
    strcpy(path, prefix);
    strcat(path, f[1]);
    st = key_open(path, 1, &key);
    if (st != 0) {
        printf("[setup] reg: cannot create %s\\%s (0x%x)\n", f[0], f[1], (unsigned int)st);
        return -1;
    }
    if (strcmp(f[3], "sz") == 0 || strcmp(f[3], "expand_sz") == 0) {
        st = value_set(key, f[2], f[3][0] == 's' ? REG_SZ : REG_EXPAND_SZ, f[4],
                       (unsigned int)strlen(f[4]) + 1);
    } else if (strcmp(f[3], "dword") == 0 && parse_u64(f[4], &num) && num <= 0xFFFFFFFFull) {
        unsigned int d = (unsigned int)num;
        st = value_set(key, f[2], REG_DWORD, &d, sizeof(d));
    } else if (strcmp(f[3], "qword") == 0 && parse_u64(f[4], &num)) {
        st = value_set(key, f[2], REG_QWORD, &num, sizeof(num));
    } else {
        printf("[setup] reg: bad type or data for %s\n", f[2]);
        key_close(key);
        return -1;
    }
    (void)nt_syscall(SSDT_NtFlushKey, key);
    key_close(key);
    if (st != 0) {
        printf("[setup] reg: %s\\%s\\%s not set (0x%x)\n", f[0], f[1], f[2], (unsigned int)st);
        return -1;
    }
    return 0;
}

/* Split the argument text at spaces, in place; a quoted run keeps its spaces
 * and loses its quotes (/D="C:\\My Apps" is one argument). Returns the count,
 * or -1 when a quote is not closed or there are more arguments than fit. */
static int build_argv(char *image, char *args, char **argv, int max)
{
    int n = 0;
    argv[n++] = image;
    for (;;) {
        char *out;
        int quoted = 0;

        while (*args == ' ')
            args++;
        if (!*args)
            break;
        if (n >= max - 1)
            return -1;
        argv[n++] = out = args;
        for (; *args && (quoted || *args != ' '); args++) {
            if (*args == '"')
                quoted = !quoted;
            else
                *out++ = *args;
        }
        if (quoted)
            return -1;
        if (*args)
            args++;
        *out = '\0';
    }
    argv[n] = (char *)0;
    return n;
}

/* 1 when `image` ends in .bat or .cmd (any case): cmd.exe runs it. */
static int is_batch(const char *image)
{
    size_t n = strlen(image);
    const char *e;

    if (n < 4)
        return 0;
    e = image + n - 4;
    return e[0] == '.' &&
           ((tolower((unsigned char)e[1]) == 'b' && tolower((unsigned char)e[2]) == 'a' &&
             tolower((unsigned char)e[3]) == 't') ||
            (tolower((unsigned char)e[1]) == 'c' && tolower((unsigned char)e[2]) == 'm' &&
             tolower((unsigned char)e[3]) == 'd'));
}

static int run_installer(char *image, char *args)
{
    static char cmd_image[] = "cmd.exe";
    static char cmd_switch[] = "/c";
    char *argv[ARGV_MAX];
    long pid;

    if (is_batch(image)) {
        /* A batch file runs as `cmd.exe /c <file> <args>`. */
        if (build_argv(image, args, argv + 2, ARGV_MAX - 2) < 0)
            return SETUP_BAD_ARGS;
        argv[0] = cmd_image;
        argv[1] = cmd_switch;
        image = cmd_image;
    } else {
        if (build_argv(image, args, argv, ARGV_MAX) < 0)
            return SETUP_BAD_ARGS;
    }
    pid = sys_fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        sys_exec(image, argv, (char *const *)0);
        sys_exit(127);
    }
    return (int)sys_waitpid((int)pid);
}

static void record_item(int index, const char *label, const char *command,
                        const char *status, int result)
{
    char path[PATH_MAX_LEN];
    char num[16];
    unsigned long long key;

    itoa(index, num, 10);
    strcpy(path, SETUP_KEY "\\Items\\");
    strcat(path, num);
    if (key_open(path, 1, &key) != 0)
        return;
    value_set_sz(key, "Label", label);
    value_set_sz(key, "Command", command);
    value_set_sz(key, "Status", status);
    value_set_dword(key, "Result", (unsigned int)result);
    key_close(key);
}

/* 1 when files on C: can be written. Writes the plan's own first byte back
 * over itself, so a writable plan is unchanged. */
static int system_drive_writable(void)
{
    HANDLE h = sys_openfile(SETUP_PLAN, 0x02);
    long n;

    if (h == INVALID_HANDLE_VALUE || h < 0)
        return 0;
    n = sys_writehandle(h, plan, 1);
    sys_closehandle(h);
    return n == 1;
}

/* setup /status: what the last run did, from the registry. */
static int show_status(void)
{
    char path[64], num[16], label[128], status[256];
    int i;

    if (ureg_get_sz("HKLM", "SOFTWARE\\Impossible\\Setup", "State", status, sizeof(status)) < 0) {
        printf("First-boot setup has not run on this system.\n");
        return 0;
    }
    printf("First-boot setup: %s\n", status);
    for (i = 1;; i++) {
        itoa(i, num, 10);
        strcpy(path, "SOFTWARE\\Impossible\\Setup\\Items\\");
        strcat(path, num);
        if (ureg_get_sz("HKLM", path, "Label", label, sizeof(label)) < 0 ||
            ureg_get_sz("HKLM", path, "Status", status, sizeof(status)) < 0)
            break;
        printf("  %s: %s\n", label, status);
    }
    if (i == 1)
        printf("  no apps\n");
    return 0;
}

static long read_plan(void)
{
    HANDLE h = sys_openfile(SETUP_PLAN, 0x01);
    long total = 0, n;

    if (h == INVALID_HANDLE_VALUE || h < 0)
        return -1;
    while (total < PLAN_MAX &&
           (n = sys_readhandle(h, plan + total, (uint32_t)(PLAN_MAX - total))) > 0)
        total += n;
    sys_closehandle(h);
    if (total >= PLAN_MAX) {
        printf("[setup] %s is larger than %d bytes; not applied\n", SETUP_PLAN, PLAN_MAX);
        return -1;
    }
    plan[total] = '\0';
    return total;
}

int main(int argc, char **argv)
{
    unsigned long long key, setup_key;
    unsigned int applied = 0, installed = 0, failed = 0, deferred = 0;
    int want_reboot = 0, writable, index = 0, version = 0;
    char *line, *next;

    if (argc == 2 && strcmp(argv[1], "/status") == 0)
        return show_status();
    if (argc < 2 || strcmp(argv[1], "/firstboot") != 0) {
        printf("usage: setup /status | /firstboot\n"
               "/status     shows which apps first-boot setup installed\n"
               "/firstboot  applies C:\\Impossible\\Setup\\setup.ini once (written by the ISO Studio)\n");
        return 2;
    }
    if (read_plan() < 0)
        return 0;                                   /* no plan: nothing to do */
    if (key_open(SETUP_DONE_KEY, 0, &key) == 0) {   /* applied on an earlier boot */
        key_close(key);
        return 0;
    }
    if (key_open(SETUP_KEY, 1, &setup_key) != 0) {
        printf("[setup] cannot create HKLM\\SOFTWARE\\Impossible\\Setup (0x%x); not applied\n",
               (unsigned int)key_open(SETUP_KEY, 1, &setup_key));
        return 1;
    }
    writable = system_drive_writable();
    value_set_sz(setup_key, "State", "running");
    (void)nt_syscall(SSDT_NtFlushKey, setup_key);
    printf("[setup] first-boot setup: applying %s\n", SETUP_PLAN);

    for (line = plan; line && *line; line = next) {
        char *cmd, *rest, *f[LINE_FIELDS];
        char command[PATH_MAX_LEN];
        int n;

        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        n = (int)strlen(line);
        if (n > 0 && line[n - 1] == '\r')
            line[--n] = '\0';
        if (n == 0 || line[0] == '#')
            continue;
        cmd = line;
        rest = strchr(line, ' ');
        if (rest)
            *rest++ = '\0';
        else
            rest = line + n;

        if (strcmp(cmd, "version") == 0) {
            unsigned long long v = 0;
            if (!parse_u64(rest, &v) || v != 1) {
                printf("[setup] plan version %s is not supported (want 1); not applied\n", rest);
                value_set_sz(setup_key, "State", "unsupported plan version");
                key_close(setup_key);
                return 1;
            }
            version = 1;
        } else if (!version) {
            printf("[setup] plan has no 'version 1' line first; not applied\n");
            value_set_sz(setup_key, "State", "plan without version");
            key_close(setup_key);
            return 1;
        } else if (strcmp(cmd, "reg") == 0) {
            if (apply_reg(rest) == 0)
                applied++;
            else
                failed++;
        } else if (strcmp(cmd, "run") == 0) {
            int rc;
            if (split_fields(rest, f) != 3) {
                printf("[setup] run: malformed line\n");
                failed++;
                continue;
            }
            index++;
            strncpy(command, f[0], sizeof(command) - 1);
            command[sizeof(command) - 1] = '\0';
            printf("[setup] installing %s ...\n", f[2]);
            rc = run_installer(f[0], f[1]);
            if (rc == 0 || rc == EXIT_REBOOT_REQUIRED || rc == EXIT_REBOOT_INITIATED) {
                installed++;
                printf("[setup] installed %s%s\n", f[2], rc ? " (restart needed)" : "");
                record_item(index, f[2], command,
                            rc ? "installed, restart needed" : "installed", rc);
            } else if (rc == SETUP_BAD_ARGS) {
                failed++;
                printf("[setup] %s failed (bad arguments)\n", f[2]);
                record_item(index, f[2], command, "bad arguments", rc);
            } else {
                failed++;
                printf("[setup] %s failed (exit %d)\n", f[2], rc);
                record_item(index, f[2], command, rc == 127 ? "cannot start" : "failed", rc);
            }
        } else if (strcmp(cmd, "defer") == 0) {
            if (split_fields(rest, f) != 3) {
                printf("[setup] defer: malformed line\n");
                failed++;
                continue;
            }
            index++;
            deferred++;
            printf("[setup] deferred %s: %s\n", f[2], f[1]);
            record_item(index, f[2], f[0], f[1], 0);
        } else if (strcmp(cmd, "reboot") == 0) {
            want_reboot = 1;
        } else {
            printf("[setup] unknown command '%s' skipped\n", cmd);
            failed++;
        }
    }

    value_set_dword(setup_key, "Applied", applied);
    value_set_dword(setup_key, "Installed", installed);
    value_set_dword(setup_key, "Failed", failed);
    value_set_dword(setup_key, "Deferred", deferred);
    value_set_sz(setup_key, "State", failed ? "complete with failures" : "complete");
    if (key_open(SETUP_DONE_KEY, 1, &key) == 0)
        key_close(key);
    (void)nt_syscall(SSDT_NtFlushKey, setup_key);
    key_close(setup_key);
    printf("[setup] done: %u settings, %u apps installed, %u deferred, %u failed\n",
           applied, installed, deferred, failed);

    if (failed || deferred)
        printf("[setup] type `setup /status` for the list\n");
    if (!writable) {
        printf("[setup] C: is read-only (started from a CD): these changes last until you turn it off.\n"
               "[setup] Write the ISO to a USB stick or disk to keep them.\n");
    } else if (want_reboot && (applied || installed)) {
        printf("[setup] restarting so the new settings take effect\n");
        sys_reboot();
    }
    return failed ? 1 : 0;
}

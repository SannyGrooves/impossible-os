/* ============================================================================
 * cmd.c -- Impossible OS Command Prompt (cmd.exe)
 *
 * User-mode REPL with line editing, command parsing, and built-in commands.
 * Equivalent to Windows cmd.exe -- linked against libc.a.
 *
 * A command that is not built in runs as a program (`x`, `x.exe` or a full
 * path), as a batch file (`.bat`/`.cmd`, one command per line), or by
 * association: a URL by its scheme's default handler
 * (HKCU ...\UrlAssociations\<scheme>\UserChoice ProgId), any other file by
 * its type (HKCR\<.ext> -> ProgID -> HKCR\<ProgID>\shell\open\command).
 * `start <file or URL>` does the same. `cmd.exe /c <command line>` runs one
 * command (or batch file) and exits with its error level.
 * ============================================================================ */

#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "ctype.h"
#include "syscall.h"
#include "ureg.h"
#include "build_info.h"

/* --- Constants --- */
#define LINE_MAX    256
#define ARGV_MAX    32
#define PROMPT      "C:\\>"
#define HISTORY_MAX 16

/* Arrow key codes (must match kernel keyboard.h) */
#define KEY_UP      0x80
#define KEY_DOWN    0x81
#define KEY_LEFT    0x82
#define KEY_RIGHT   0x83

/* --- Command history ring buffer --- */
static char history[HISTORY_MAX][LINE_MAX];
static int  history_count = 0;     /* total entries stored */
static int  history_idx   = 0;     /* next write slot */

static void history_add(const char *line)
{
    if (strlen(line) == 0)
        return;
    /* Don't add duplicates of the last entry */
    if (history_count > 0) {
        int prev = (history_idx - 1 + HISTORY_MAX) % HISTORY_MAX;
        if (strcmp(history[prev], line) == 0)
            return;
    }
    strcpy(history[history_idx], line);
    history_idx = (history_idx + 1) % HISTORY_MAX;
    if (history_count < HISTORY_MAX)
        history_count++;
}

/* Clear the current line on screen and replace with new text */
static void line_replace(char *buf, int *pos, const char *newtext)
{
    int i;
    /* Move cursor to start of input and clear */
    for (i = 0; i < *pos; i++)
        putchar('\b');
    for (i = 0; i < *pos; i++)
        putchar(' ');
    for (i = 0; i < *pos; i++)
        putchar('\b');

    /* Copy and display new text */
    strcpy(buf, newtext);
    *pos = (int)strlen(buf);
    printf("%s", buf);
}

/* --- Line editing --- */
static int readline(char *buf, int max)
{
    int pos = 0;
    int hist_pos = history_count;  /* start past the end = "new line" */
    int overlong = 0;              /* a character arrived with the line full */
    char c;

    /* The line ends only at Enter, Ctrl+C or EOF: a full buffer never runs
     * a command early, and a line that overflowed is refused whole at Enter
     * (cmd.exe's "The input line is too long."), never run truncated. */
    for (;;) {
        if (sys_read(STDIN_FD, &c, 1) <= 0)
            continue;

        if (c == '\n' || c == '\r') {
            putchar('\n');
            if (overlong) {
                printf("The input line is too long.\n");
                pos = 0;
            }
            break;
        }

        if (c == '\b' || c == 127) {
            if (pos > 0) {
                pos--;
                printf("\b \b");
            }
            continue;
        }

        if (c == 3) {   /* Ctrl+C */
            printf("^C\n");
            pos = 0;
            overlong = 0;
            break;
        }

        if (c == 4) {   /* Ctrl+D on empty line = EOF */
            if (pos == 0) {
                printf("\n");
                return -1;
            }
            continue;
        }

        /* Arrow key: up = previous history */
        if ((unsigned char)c == KEY_UP) {
            if (hist_pos > 0 && history_count > 0) {
                hist_pos--;
                int real = (history_idx - history_count + hist_pos
                            + HISTORY_MAX) % HISTORY_MAX;
                line_replace(buf, &pos, history[real]);
            }
            continue;
        }

        /* Arrow key: down = next history / clear */
        if ((unsigned char)c == KEY_DOWN) {
            if (hist_pos < history_count - 1) {
                hist_pos++;
                int real = (history_idx - history_count + hist_pos
                            + HISTORY_MAX) % HISTORY_MAX;
                line_replace(buf, &pos, history[real]);
            } else if (hist_pos < history_count) {
                hist_pos = history_count;
                line_replace(buf, &pos, "");
            }
            continue;
        }

        if (isprint(c)) {
            if (pos >= max - 1) {
                overlong = 1;      /* dropped, not echoed */
                continue;
            }
            buf[pos++] = c;
            putchar(c);
        }
    }

    buf[pos] = '\0';
    return pos;
}

/* Command parsing uses the libc cmd_tokenize (Windows quoting rules) so quoted
 * arguments with embedded spaces survive into argv. */

/* --- Built-in commands --- */

static void cmd_help(void)
{
    printf("Impossible OS Command Prompt v" BUILD_VERSION " - Commands:\n\n");
    printf("  help              Show this message\n");
    printf("  echo [args...]    Print arguments\n");
    printf("  clear             Clear the screen\n");
    printf("  uname             System information\n");
    printf("  ver / version     OS version + build info\n");
    printf("  ls                List files on C:\\\n");
    printf("  cat <file>        Print file contents\n");
    printf("  ps                List running processes\n");
    printf("  kill <pid>        Terminate a process\n");
    printf("  sysinfo <subcmd>  System inventory (subcmd: firmware-updates)\n");
    printf("  uptime            Show system uptime\n");
    printf("  ping <ip>         Send ICMP echo request\n");
    printf("  ifconfig          Show network configuration\n");
    printf("  reboot            Reboot the system\n");
    printf("  shutdown          Power off the system\n");
    printf("  start <file|URL>  Open with the default program\n");
    printf("  exit [code]       Exit the shell\n");
    printf("\n  Anything else runs as a program, a .bat/.cmd batch file, or\n");
    printf("  opens with the program its file type or URL scheme is set to.\n");
}

static void cmd_echo(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (i > 1) putchar(' ');
        printf("%s", argv[i]);
    }
    putchar('\n');
}

static void cmd_clear(void)
{
    printf("\033[2J\033[H");
}

static void cmd_uname(void)
{
    printf("Impossible OS x86_64\n");
}

static void cmd_version(void)
{
    printf("Impossible OS v" BUILD_VERSION " (build %d, " BUILD_BRANCH "@" BUILD_COMMIT ", " BUILD_TIMESTAMP ")\n",
           BUILD_NUMBER);
    printf("  Architecture: x86-64 (Long Mode)\n");
    printf("  Shell:        cmd.exe\n");
    printf("  Libc:         minimal freestanding\n");
}

static void cmd_ls(void)
{
    char name[256];
    unsigned int i;

    printf("  Files on C:\\:\n");
    for (i = 0; ; i++) {
        if (sys_readdir(name, sizeof(name), i) < 0)
            break;
        printf("    %s\n", name);
    }
}

static void cmd_cat(int argc, char **argv)
{
    char buf[4096];
    long n;

    if (argc < 2) {
        printf("Usage: cat <filename>\n");
        return;
    }

    n = sys_readfile(argv[1], buf, sizeof(buf) - 1);
    if (n < 0) {
        printf("cat: %s: file not found\n", argv[1]);
        return;
    }

    buf[n] = '\0';
    printf("%s", buf);
    /* Add newline if file doesn't end with one */
    if (n > 0 && buf[n - 1] != '\n')
        putchar('\n');
}

static const char *state_name(unsigned int state)
{
    switch (state) {
    case TASK_READY:   return "READY";
    case TASK_RUNNING: return "RUNNING";
    case TASK_DEAD:    return "DEAD";
    case TASK_WAITING: return "WAITING";
    default:           return "?";
    }
}

static void cmd_ps(void)
{
    struct proc_info procs[32];
    long count;
    int i;

    count = sys_getprocs(procs, sizeof(procs));
    if (count < 0) {
        printf("ps: failed to get process list\n");
        return;
    }

    printf("  PID  STATE      NAME\n");
    printf("  ---  --------   ----\n");
    for (i = 0; i < count && i < 32; i++) {
        printf("  %-4u %-10s %s\n",
               procs[i].pid,
               state_name(procs[i].state),
               procs[i].name[0] ? procs[i].name : "(unnamed)");
    }
}

static void cmd_kill(int argc, char **argv)
{
    int pid;
    if (argc < 2) {
        printf("Usage: kill <pid>\n");
        return;
    }
    pid = atoi(argv[1]);
    if (pid <= 0) {
        printf("kill: invalid PID\n");
        return;
    }
    if (sys_kill(pid) < 0) {
        printf("kill: failed to kill PID %d\n", pid);
    } else {
        printf("kill: sent to PID %d\n", pid);
    }
}

static void cmd_uptime(void)
{
    long secs = sys_uptime();
    long hours = secs / 3600;
    long mins = (secs % 3600) / 60;
    long s = secs % 60;

    printf("  Uptime: ");
    if (hours > 0)
        printf("%ldh ", hours);
    if (mins > 0 || hours > 0)
        printf("%ldm ", mins);
    printf("%lds\n", s);
}

static void cmd_reboot(void)
{
    printf("Rebooting...\n");
    sys_reboot();
}

static void cmd_shutdown(void)
{
    printf("Shutting down...\n");
    sys_shutdown();
}

/* Parse "a.b.c.d" → big-endian IP (network byte order) */
static unsigned int parse_ip(const char *s)
{
    unsigned int a = 0, b = 0, c = 0, d = 0;
    int i, field = 0;
    unsigned int cur = 0;

    for (i = 0; s[i]; i++) {
        if (s[i] >= '0' && s[i] <= '9') {
            cur = cur * 10 + (unsigned int)(s[i] - '0');
        } else if (s[i] == '.') {
            if (field == 0) a = cur;
            else if (field == 1) b = cur;
            else if (field == 2) c = cur;
            cur = 0;
            field++;
        }
    }
    d = cur;
    /* Return in big-endian (network byte order for x86 little-endian) */
    return a | (b << 8) | (c << 16) | (d << 24);
}

static void print_ip(unsigned int ip)
{
    printf("%u.%u.%u.%u",
           ip & 0xFF, (ip >> 8) & 0xFF,
           (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
}

static void cmd_ping(int argc, char **argv)
{
    unsigned int ip;
    int i;

    if (argc < 2) {
        printf("Usage: ping <ip_address>\n");
        return;
    }

    ip = parse_ip(argv[1]);
    printf("PING ");
    print_ip(ip);
    printf("\n");

    for (i = 1; i <= 4; i++) {
        sys_ping(ip, i);
        printf("  Sent echo request seq=%d\n", i);

        /* Wait a bit for reply (simple busy-wait) */
        {
            int j;
            for (j = 0; j < 500000; j++)
                sys_yield();
        }
    }
}

static void cmd_ifconfig(void)
{
    struct user_net_config cfg;
    sys_netinfo(&cfg, sizeof(cfg));

    printf("  eth0:\n");
    printf("    MAC:     %x:%x:%x:%x:%x:%x\n",
           (unsigned int)cfg.mac[0], (unsigned int)cfg.mac[1],
           (unsigned int)cfg.mac[2], (unsigned int)cfg.mac[3],
           (unsigned int)cfg.mac[4], (unsigned int)cfg.mac[5]);

    if (cfg.configured) {
        printf("    IP:      ");
        print_ip(cfg.ip);
        printf("\n    Subnet:  ");
        print_ip(cfg.subnet);
        printf("\n    Gateway: ");
        print_ip(cfg.gateway);
        printf("\n    DNS:     ");
        print_ip(cfg.dns);
        printf("\n");
    } else {
        printf("    IP:      (not configured, DHCP pending)\n");
    }
}

/* fork+exec a child .exe and wait for completion.  Returns the child's exit
 * status, or -1 on fork/exec failure.  Output goes straight to the same
 * stdout/serial as cmd.exe -- the child inherits the console handles. */
static int run_external(const char *path, char *const argv[])
{
    long pid = sys_fork();
    if (pid < 0) {
        printf("cmd: fork failed (%ld)\n", pid);
        return -1;
    }
    if (pid == 0) {
        /* Child: exec replaces the cmd.exe image with the child .exe, passing
         * the tokenized argv (envp NULL -> exec PRESERVES the child's current
         * environment). NOTE: fork does not yet copy the parent env (env_copy is
         * unwired -- TODO-12 s7), so the child's env is EMPTY until that lands; it
         * does NOT inherit cmd.exe's PATH/defaults today. On success exec never
         * returns; on failure, fall through to sys_exit(127) so the parent's
         * waitpid sees a distinct code. */
        sys_exec(path, argv, (char *const *)0);
        sys_exit(127);
    }
    /* Parent: wait for the child to finish.  sys_waitpid returns the child's
     * exit status as a positive int (or -1 if the child was killed). */
    return (int)sys_waitpid((int)pid);
}

static void cmd_sysinfo(int argc, char **argv)
{
    /* The sysinfo binary owns subcommand parsing. Forward the full argv tail
     * (argv[0]="sysinfo" + any subcommand) through fork+exec; no subcommand ->
     * sysinfo prints its own usage. */
    (void)argc;
    /* SYS_EXEC resolves the image under C:\ root; pass the bare filename as the
     * path and the shell's argv as the child argument vector. */
    int rc = run_external("sysinfo.exe", argv);
    if (rc < 0)
        printf("sysinfo: external exec failed (sysinfo.exe missing or kernel exec disabled)\n");
}

/* --- Programs, batch files and associations --- */

#define CMD_NOT_FOUND   9009    /* Windows cmd.exe's level for an unknown command */
#define BATCH_MAX       65536
#define ASSOC_MAX       512

static int g_errorlevel;
static int g_batch_depth;

static int dispatch(int argc, char **argv);

/* Lower-case extension of the last path component, with its dot; "" for none. */
static const char *path_ext(const char *path, char *buf, int cap)
{
    const char *dot = (const char *)0, *p;
    int i;

    for (p = path; *p; p++) {
        if (*p == '.')
            dot = p;
        else if (*p == '\\' || *p == '/' || *p == ':')
            dot = (const char *)0;
    }
    if (!dot) {
        buf[0] = '\0';
        return buf;
    }
    for (i = 0; dot[i] && i < cap - 1; i++)
        buf[i] = (char)tolower((unsigned char)dot[i]);
    buf[i] = '\0';
    return buf;
}

static int is_batch_ext(const char *ext)
{
    return strcmp(ext, ".bat") == 0 || strcmp(ext, ".cmd") == 0;
}

/* `cmd.exe /c` lines and batch lines go through the same dispatcher, so a
 * built-in, a program and a nested batch file behave alike. */
static int run_line(char *line)
{
    char *argv[ARGV_MAX];
    int argc = cmd_tokenize(line, argv, ARGV_MAX);

    if (argc <= 0)
        return 0;
    return dispatch(argc, argv);
}

/* Run a batch file: one command per line. Blank lines, `rem`, `::` and
 * `echo off`/`on` are skipped; a leading `@` is dropped; `exit /b [n]` ends
 * it. A line that fails sets the error level and the next line still runs,
 * as in Windows; the file's result is its last failure, 0 when none failed. */
static int run_batch(const char *path)
{
    static char text[BATCH_MAX + 1];
    char line[LINE_MAX];
    HANDLE h;
    long total = 0, n;
    int worst = 0, pos;
    char *p, *end;

    if (g_batch_depth >= 4) {
        printf("cmd: %s: batch files nested too deeply\n", path);
        return 1;
    }
    h = sys_openfile(path, 0x01);
    if (h == INVALID_HANDLE_VALUE || h < 0) {
        printf("cmd: %s: file not found\n", path);
        return CMD_NOT_FOUND;
    }
    while (total < BATCH_MAX &&
           (n = sys_readhandle(h, text + total, (uint32_t)(BATCH_MAX - total))) > 0)
        total += n;
    sys_closehandle(h);
    if (total >= BATCH_MAX) {
        printf("cmd: %s: larger than %d bytes\n", path, BATCH_MAX);
        return 1;
    }
    text[total] = '\0';

    g_batch_depth++;
    for (p = text; *p; p = end) {
        int rc;

        end = p;
        while (*end && *end != '\n')
            end++;
        pos = 0;
        while (p < end && pos < LINE_MAX - 1) {
            if (*p != '\r')
                line[pos++] = *p;
            p++;
        }
        line[pos] = '\0';
        if (*end == '\n')
            end++;
        if (p < end - 1 && pos == LINE_MAX - 1) {
            printf("cmd: %s: a line is longer than %d characters\n", path, LINE_MAX - 1);
            worst = 1;
            continue;
        }

        p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '@')
            p++;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p || (p[0] == ':' && p[1] == ':'))
            continue;
        if (strncmp(p, "rem", 3) == 0 && (p[3] == '\0' || p[3] == ' '))
            continue;
        if (strcmp(p, "echo off") == 0 || strcmp(p, "echo on") == 0)
            continue;
        if (strncmp(p, "exit /b", 7) == 0 && (p[7] == '\0' || p[7] == ' ')) {
            worst = p[7] ? atoi(p + 8) : g_errorlevel;
            break;
        }
        rc = run_line(p);
        if (rc < 0) {               /* `exit [code]` inside a batch file */
            worst = rc + 256;
            break;
        }
        if (g_errorlevel != 0)
            worst = g_errorlevel;
    }
    g_batch_depth--;
    return worst;
}

/* Expand an open command: "%1" and "%L" become `target` (quoted when it holds
 * a space); a template with neither gets the target appended. */
static int expand_open_command(const char *tmpl, const char *target, char *out, int cap)
{
    int o = 0, used = 0, quote = strchr(target, ' ') != (char *)0;
    const char *t;

    for (t = tmpl; *t; t++) {
        if (t[0] == '%' && (t[1] == '1' || t[1] == 'L' || t[1] == 'l')) {
            int q = quote && !(t > tmpl && t[-1] == '"');
            int k;

            if (o + (int)strlen(target) + 2 >= cap)
                return -1;
            if (q) out[o++] = '"';
            for (k = 0; target[k]; k++)
                out[o++] = target[k];
            if (q) out[o++] = '"';
            used = 1;
            t++;
            continue;
        }
        if (o + 1 >= cap)
            return -1;
        out[o++] = *t;
    }
    if (!used) {
        if (o + (int)strlen(target) + 4 >= cap)
            return -1;
        out[o++] = ' ';
        if (quote) out[o++] = '"';
        while (*target)
            out[o++] = *target++;
        if (quote) out[o++] = '"';
    }
    out[o] = '\0';
    return o;
}

/* The open command for a URL (by scheme) or a file (by extension), into
 * cmd[cap]; -1 when nothing is associated. */
static int assoc_command(const char *target, char *cmd, int cap)
{
    char progid[128], path[ASSOC_MAX], ext[24];
    const char *sep = strstr(target, "://");

    if (sep) {
        char scheme[32];
        int n = (int)(sep - target), i;

        if (n <= 0 || n >= (int)sizeof(scheme))
            return -1;
        for (i = 0; i < n; i++)
            scheme[i] = (char)tolower((unsigned char)target[i]);
        scheme[n] = '\0';
        strcpy(path, "Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\");
        strcat(path, scheme);
        strcat(path, "\\UserChoice");
        if (ureg_get_sz("HKCU", path, "ProgId", progid, sizeof(progid)) <= 0) {
            /* No user choice: the scheme's own class key (HKCR\http\shell\...). */
            strcpy(progid, scheme);
        }
    } else {
        path_ext(target, ext, sizeof(ext));
        if (!ext[0] || ureg_get_sz("HKCR", ext, "", progid, sizeof(progid)) <= 0)
            return -1;
    }
    if (strlen(progid) + 24 > sizeof(path))
        return -1;
    strcpy(path, progid);
    strcat(path, "\\shell\\open\\command");
    return ureg_get_sz("HKCR", path, "", cmd, (unsigned int)cap) > 0 ? 0 : -1;
}

/* Open a file or URL with the program it is associated with. */
static int open_by_association(const char *target)
{
    char tmpl[ASSOC_MAX], line[ASSOC_MAX];

    if (assoc_command(target, tmpl, sizeof(tmpl)) != 0) {
        printf("cmd: no program is set to open %s\n", target);
        return CMD_NOT_FOUND;
    }
    if (expand_open_command(tmpl, target, line, sizeof(line)) < 0 ||
        (int)strlen(line) >= LINE_MAX) {
        printf("cmd: the open command for %s is too long\n", target);
        return 1;
    }
    {
        char copy[LINE_MAX];
        int rc;

        strcpy(copy, line);
        rc = run_line(copy);
        return rc < 0 ? 0 : g_errorlevel;
    }
}

/* Not a built-in: a program, a batch file, a URL or an associated file. */
static int run_command(int argc, char **argv)
{
    char ext[24], image[LINE_MAX];
    const char *name = argv[0];
    int rc;

    (void)argc;
    if (strstr(name, "://"))
        return open_by_association(name);
    path_ext(name, ext, sizeof(ext));
    if (is_batch_ext(ext))
        return run_batch(name);
    if (ext[0] && strcmp(ext, ".exe") != 0 && strcmp(ext, ".com") != 0)
        return open_by_association(name);
    if (!ext[0]) {
        if (strlen(name) + 5 > sizeof(image))
            return CMD_NOT_FOUND;
        strcpy(image, name);
        strcat(image, ".exe");
        argv[0] = image;
    }
    rc = run_external(argv[0], argv);
    if (rc == 127 || rc < 0) {
        printf("'%s' is not recognized as an internal or external command,\n", name);
        printf("operable program or batch file.\n");
        return CMD_NOT_FOUND;
    }
    return rc;
}

static int cmd_start(int argc, char **argv)
{
    char ext[24];

    if (argc < 2) {
        printf("Usage: start <file or URL>\n");
        return 1;
    }
    path_ext(argv[1], ext, sizeof(ext));
    if (!strstr(argv[1], "://") && (!ext[0] || strcmp(ext, ".exe") == 0 || is_batch_ext(ext)))
        return run_command(argc - 1, argv + 1);
    return open_by_association(argv[1]);
}

/* --- Command dispatch --- */
static int dispatch(int argc, char **argv)
{
    if (argc == 0)
        return 0;
    g_errorlevel = 0;

    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0)
        cmd_help();
    else if (strcmp(argv[0], "echo") == 0)
        cmd_echo(argc, argv);
    else if (strcmp(argv[0], "clear") == 0 || strcmp(argv[0], "cls") == 0)
        cmd_clear();
    else if (strcmp(argv[0], "uname") == 0)
        cmd_uname();
    else if (strcmp(argv[0], "version") == 0 || strcmp(argv[0], "ver") == 0)
        cmd_version();
    else if (strcmp(argv[0], "ls") == 0 || strcmp(argv[0], "dir") == 0)
        cmd_ls();
    else if (strcmp(argv[0], "cat") == 0 || strcmp(argv[0], "type") == 0)
        cmd_cat(argc, argv);
    else if (strcmp(argv[0], "ps") == 0)
        cmd_ps();
    else if (strcmp(argv[0], "kill") == 0)
        cmd_kill(argc, argv);
    else if (strcmp(argv[0], "sysinfo") == 0)
        cmd_sysinfo(argc, argv);
    else if (strcmp(argv[0], "uptime") == 0)
        cmd_uptime();
    else if (strcmp(argv[0], "ping") == 0)
        cmd_ping(argc, argv);
    else if (strcmp(argv[0], "ifconfig") == 0 || strcmp(argv[0], "ipconfig") == 0)
        cmd_ifconfig();
    else if (strcmp(argv[0], "reboot") == 0)
        cmd_reboot();
    else if (strcmp(argv[0], "shutdown") == 0)
        cmd_shutdown();
    else if (strcmp(argv[0], "start") == 0)
        g_errorlevel = cmd_start(argc, argv);
    else if (strcmp(argv[0], "exit") == 0) {
        int code = argc > 1 ? atoi(argv[1]) : 0;
        return code - 256;
    } else
        g_errorlevel = run_command(argc, argv);
    return 0;
}

/* --- Main REPL --- */
int main(int main_argc, char **main_argv)
{
    char line[LINE_MAX];
    char *argv[ARGV_MAX];
    int argc, len, result;

    /* cmd.exe /c <command line>: run it once, exit with its error level. */
    if (main_argc >= 3 && (strcmp(main_argv[1], "/c") == 0 || strcmp(main_argv[1], "/C") == 0)) {
        int i, pos = 0;

        for (i = 2; i < main_argc; i++) {
            int k, quote = strchr(main_argv[i], ' ') != (char *)0;

            if (pos + (int)strlen(main_argv[i]) + 4 >= LINE_MAX) {
                printf("cmd: command line too long\n");
                return 1;
            }
            if (i > 2) line[pos++] = ' ';
            if (quote) line[pos++] = '"';
            for (k = 0; main_argv[i][k]; k++)
                line[pos++] = main_argv[i][k];
            if (quote) line[pos++] = '"';
        }
        line[pos] = '\0';
        result = run_line(line);
        return result < 0 ? result + 256 : g_errorlevel;
    }

    printf("Impossible OS [Version " BUILD_VERSION "]\n");
    printf("(c) Rizonesoft. All rights reserved.\n");
    printf("\n");

    /* First-boot setup: setup.exe applies an ISO profile's settings and
     * installs its apps once (user/setup.c). With no plan, or the plan
     * already applied, it returns at once and prints nothing. */
    {
        char *setup_argv[] = { "setup.exe", "/firstboot", (char *)0 };
        (void)run_external("setup.exe", setup_argv);
    }

    for (;;) {
        printf(PROMPT);

        len = readline(line, LINE_MAX);
        if (len < 0) {
            printf("exit\n");
            break;
        }
        if (len == 0)
            continue;

        /* Add to history before parsing (parse modifies the string) */
        history_add(line);

        argc = cmd_tokenize(line, argv, ARGV_MAX);
        result = dispatch(argc, argv);

        if (result < 0)
            return result + 256;
    }

    return 0;
}

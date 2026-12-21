/* ============================================================================
 * ureg.h -- read-only registry access for user programs (header only)
 *
 * Opens a key by its Win32 root and path and reads a REG_SZ / REG_EXPAND_SZ
 * value through NtOpenKey + NtQueryValueKey. The kernel registry keeps names
 * and string data as narrow NUL-terminated text, so they are passed and
 * returned that way. Roots map to the NT namespace the kernel resolves
 * (nt_reg_resolve_path); user/setup.c writes through the same mapping.
 * ============================================================================ */
#ifndef USER_UREG_H
#define USER_UREG_H

#include "string.h"
#include "ntsys.h"

#define UREG_KEY_READ          0x20019u
#define UREG_REG_SZ            1u
#define UREG_REG_EXPAND_SZ     2u
#define UREG_VALUE_PARTIAL     2u      /* KeyValuePartialInformation */
#define UREG_PATH_MAX          512

typedef struct {
    unsigned short     Length;
    unsigned short     MaximumLength;
    unsigned int       pad;
    const char        *Buffer;
} ureg_ustr_t;

typedef struct {
    unsigned long long Length;
    int                RootDirectory;
    unsigned int       pad1;
    ureg_ustr_t       *ObjectName;
    unsigned int       Attributes;
    unsigned int       pad2;
    void              *SecurityDescriptor;
    void              *SecurityQualityOfService;
} ureg_oa_t;

static inline void ureg_ustr(ureg_ustr_t *u, const char *s)
{
    size_t n = strlen(s);

    u->Length = (unsigned short)(n > 0xFFFE ? 0xFFFE : n);
    u->MaximumLength = (unsigned short)(u->Length + 1);
    u->pad = 0;
    u->Buffer = s;
}

/* "HKLM", "HKCU", "HKU" or "HKCR" -> NT prefix; NULL for anything else. */
static inline const char *ureg_root_prefix(const char *root)
{
    if (strcmp(root, "HKLM") == 0) return "\\Registry\\Machine\\";
    if (strcmp(root, "HKCU") == 0) return "\\Registry\\User\\Default\\";
    if (strcmp(root, "HKU") == 0)  return "\\Registry\\User\\";
    if (strcmp(root, "HKCR") == 0) return "\\Registry\\Machine\\SOFTWARE\\Classes\\";
    return (const char *)0;
}

/* Read value `name` ("" for the default value) of root\path as a string into
 * out[cap]. Returns its length, or -1 when the key or value is absent, it is
 * not a string, or it does not fit. */
static inline int ureg_get_sz(const char *root, const char *path, const char *name,
                              char *out, unsigned int cap)
{
    char full[UREG_PATH_MAX];
    const char *prefix = ureg_root_prefix(root);
    ureg_ustr_t kname, vname;
    ureg_oa_t oa;
    int handle = -1;
    unsigned long long key, st;
    unsigned int got = 0, len, type;
    _Alignas(8) unsigned char info[12 + UREG_PATH_MAX];

    if (!prefix || !out || cap == 0 || strlen(prefix) + strlen(path) + 1 > sizeof(full))
        return -1;
    strcpy(full, prefix);
    strcat(full, path);
    ureg_ustr(&kname, full);
    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.RootDirectory = -1;
    oa.ObjectName = &kname;
    st = nt_syscall(SSDT_NtOpenKey, NT_ARG(&handle), UREG_KEY_READ, NT_ARG(&oa));
    if (st != 0)
        return -1;
    key = (unsigned long long)(long long)handle;
    ureg_ustr(&vname, name);
    st = nt_syscall(SSDT_NtQueryValueKey, key, NT_ARG(&vname), UREG_VALUE_PARTIAL,
                    NT_ARG(info), (unsigned long long)sizeof(info), NT_ARG(&got));
    (void)nt_syscall(SSDT_NtClose, key);
    if (st != 0)
        return -1;
    /* KEY_VALUE_PARTIAL_INFORMATION: TitleIndex, Type, DataLength, Data[]. */
    memcpy(&type, info + 4, sizeof(type));
    memcpy(&len, info + 8, sizeof(len));
    if ((type != UREG_REG_SZ && type != UREG_REG_EXPAND_SZ) || len > sizeof(info) - 12)
        return -1;
    while (len > 0 && info[12 + len - 1] == '\0')
        len--;
    if (len + 1 > cap)
        return -1;
    memcpy(out, info + 12, len);
    out[len] = '\0';
    return (int)len;
}

#endif /* USER_UREG_H */

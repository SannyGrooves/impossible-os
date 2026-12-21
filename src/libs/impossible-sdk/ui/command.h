/* Portable UI command object shared across buttons, menu items, accelerators, and access keys. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "icon_data.h"
#include "input.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Standard WinUI command kinds supported by im_command_init_standard. */
typedef enum im_standard_command_kind {
    IM_STD_CMD_NONE = 0,
    IM_STD_CMD_CUT = 1,
    IM_STD_CMD_COPY = 2,
    IM_STD_CMD_PASTE = 3,
    IM_STD_CMD_SELECT_ALL = 4,
    IM_STD_CMD_DELETE = 5,
    IM_STD_CMD_SHARE = 6,
    IM_STD_CMD_SAVE = 7,
    IM_STD_CMD_OPEN = 8,
    IM_STD_CMD_CLOSE = 9,
    IM_STD_CMD_PAUSE = 10,
    IM_STD_CMD_PLAY = 11,
    IM_STD_CMD_STOP = 12,
    IM_STD_CMD_FORWARD = 13,
    IM_STD_CMD_BACKWARD = 14,
    IM_STD_CMD_UNDO = 15,
    IM_STD_CMD_REDO = 16,
    IM_STD_CMD_COUNT
} im_standard_command_kind;

/* Bitmask of command fields that changed in an observer notification. */
typedef enum im_command_change_flags {
    IM_CMD_CHANGED_LABEL       = 1u << 0,
    IM_CMD_CHANGED_DESCRIPTION = 1u << 1,
    IM_CMD_CHANGED_ICON        = 1u << 2,
    IM_CMD_CHANGED_KEYS        = 1u << 3,
    IM_CMD_CHANGED_ACCESS_KEY  = 1u << 4,
    IM_CMD_CHANGED_ENABLED     = 1u << 5,
    IM_CMD_CHANGED_CHECKED     = 1u << 6,
    IM_CMD_CHANGED_CAN_EXECUTE = 1u << 7,
    IM_CMD_CHANGED_DESTROYED   = 1u << 8
} im_command_change_flags;

/* Keyboard shortcut chord (virtual-key code plus IM_INPUT_MOD_* mask). */
typedef struct im_key_chord {
    uint32_t key;       /* Win32 virtual-key code (e.g. 'C', 0x2E VK_DELETE, 0x70 VK_F1) */
    uint32_t modifiers; /* IM_INPUT_MOD_* bitmask (IM_INPUT_MOD_CTRL, IM_INPUT_MOD_SHIFT, IM_INPUT_MOD_ALT) */
} im_key_chord;

/* Fixed buffer limits for im_command strings and key chords. */
enum {
    IM_COMMAND_MAX_KEYS = 4,
    IM_COMMAND_MAX_LABEL = 128,
    IM_COMMAND_MAX_DESC = 256,
    IM_COMMAND_MAX_ACCESS_KEY = 16
};

/* Portable UI command shared by buttons, menu items, accelerators, and access keys. */
typedef struct im_command {
    im_allocator alloc;
    im_standard_command_kind standard_kind;
    char label[IM_COMMAND_MAX_LABEL];
    char description[IM_COMMAND_MAX_DESC];
    char access_key[IM_COMMAND_MAX_ACCESS_KEY];
    im_icon_id icon;
    im_key_chord keys[IM_COMMAND_MAX_KEYS];
    uint32_t key_count;
    bool enabled;
    bool checkable;
    bool checked;
    bool (*can_exec_fn)(const struct im_command *cmd, IM_CONTEXT void *param, IM_CONTEXT void *ctx);
    IM_CONTEXT void *can_exec_ctx;
    void (*exec_fn)(struct im_command *cmd, IM_CONTEXT void *param, IM_CONTEXT void *ctx);
    IM_CONTEXT void *exec_ctx;
    struct im_command_observer_slot *observers;
    uint32_t observer_count;
    uint32_t observer_cap;
    uint32_t next_observer_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
    bool destroyed_notified;
} im_command;

/* Predicate queried before executing a command. */
typedef bool (*im_command_can_exec_fn)(const im_command *cmd, IM_CONTEXT void *param, IM_CONTEXT void *ctx);

/* Execution handler invoked when a command runs. */
typedef void (*im_command_exec_fn)(im_command *cmd, IM_CONTEXT void *param, IM_CONTEXT void *ctx);

/* Observer notified whenever command metadata or state changes. */
typedef void (*im_command_observer_fn)(im_command *cmd, uint32_t changed_flags, IM_CONTEXT void *ctx);

/* Internal tombstone-safe observer slot stored on im_command. */
typedef struct im_command_observer_slot {
    im_command_observer_fn fn;
    IM_CONTEXT void *ctx;
    uint32_t id;
    bool active;
    bool added_during_dispatch;
} im_command_observer_slot;

/* Initialize an empty command with allocator alloc (enabled=true, icon=IM_ICON_NONE). */
void im_command_init(im_command *cmd, im_allocator alloc);

/* Initialize cmd from a WinUI StandardUICommandKind using clean-room labels and Impossible Symbols.
   Returns false if cmd is NULL or kind is out of range. */
bool im_command_init_standard(im_command *cmd, im_allocator alloc, im_standard_command_kind kind);

/* Destroy cmd, notifying observers with IM_CMD_CHANGED_DESTROYED; defers freeing while dispatch_depth > 0. */
void im_command_destroy(im_command *cmd);

/* Set the UTF-8 display label and notify observers if changed. */
bool im_command_set_label(im_command *cmd, const char *utf8);

/* Set the UTF-8 description and notify observers if changed. */
bool im_command_set_description(im_command *cmd, const char *utf8);

/* Set the Impossible Symbols icon ID and notify observers if changed. */
bool im_command_set_icon(im_command *cmd, im_icon_id icon);

/* Set the UTF-8 access-key string and notify observers if changed. */
bool im_command_set_access_key(im_command *cmd, const char *access_key);

/* Replace the keyboard accelerator chords on cmd and notify observers if changed. */
bool im_command_set_keys(im_command *cmd, const im_key_chord *keys, uint32_t count);

/* Enable or disable cmd and notify observers if changed. */
void im_command_set_enabled(im_command *cmd, bool enabled);

/* Set whether cmd supports toggle/checked state. */
void im_command_set_checkable(im_command *cmd, bool checkable);

/* Set the checked state of cmd and notify observers if changed. */
void im_command_set_checked(im_command *cmd, bool checked);

/* Bind execute and can-execute handlers. */
void im_command_set_handlers(im_command *cmd, im_command_exec_fn exec_fn, IM_CONTEXT void *exec_ctx,
                             im_command_can_exec_fn can_exec_fn, IM_CONTEXT void *can_exec_ctx);

/* Query whether cmd can execute with param (requires enabled && (!can_exec_fn || can_exec_fn(...))). */
bool im_command_can_execute(const im_command *cmd, IM_CONTEXT void *param);

/* Notify all observers that can-execute state may have changed. */
void im_command_notify_can_execute_changed(im_command *cmd);

/* Execute cmd with param if enabled and can_execute returns true. Returns true if executed. */
bool im_command_execute(im_command *cmd, IM_CONTEXT void *param);

/* Subscribe an observer (returns non-zero observer ID on success, 0 on OOM/invalid). */
uint32_t im_command_add_observer(im_command *cmd, im_command_observer_fn fn, IM_CONTEXT void *ctx);

/* Unsubscribe a previously added observer by ID. */
bool im_command_remove_observer(im_command *cmd, uint32_t observer_id);

#ifdef __cplusplus
}
#endif

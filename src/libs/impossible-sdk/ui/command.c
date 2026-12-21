#include "command.h"
#include "strings/commands.h"

static void cmd_zero(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0u;
}

static size_t cmd_strlen(const char *s) {
    if (!s) return 0u;
    size_t n = 0u;
    while (s[n]) ++n;
    return n;
}

static bool cmd_streq(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool cmd_copy_str(char *dst, size_t cap, const char *src) {
    if (!src) src = "";
    size_t len = cmd_strlen(src);
    if (len + 1u > cap) return false;
    for (size_t i = 0; i <= len; ++i) dst[i] = src[i];
    return true;
}

static void cmd_notify(im_command *cmd, uint32_t flags);

static void cmd_compact_and_finish(im_command *cmd) {
    if (!cmd || cmd->dispatch_depth > 0u) return;
    if (cmd->destroy_pending) {
        if (!cmd->destroyed_notified) {
            cmd->destroyed_notified = true;
            cmd_notify(cmd, IM_CMD_CHANGED_DESTROYED);
            return;
        }
        if (cmd->observers && cmd->alloc.free) {
            cmd->alloc.free(cmd->alloc.ctx, cmd->observers, (size_t)cmd->observer_cap * sizeof(im_command_observer_slot));
        }
        cmd->observers = NULL;
        cmd->observer_count = 0u;
        cmd->observer_cap = 0u;
        cmd->destroy_pending = false;
        cmd->destroyed_notified = false;
        return;
    }
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < cmd->observer_count; ++i) {
        if (cmd->observers[i].active) {
            cmd->observers[i].added_during_dispatch = false;
            if (w != i) cmd->observers[w] = cmd->observers[i];
            ++w;
        }
    }
    cmd->observer_count = w;
}

static void cmd_notify(im_command *cmd, uint32_t flags) {
    if (!cmd || flags == 0u || cmd->observer_count == 0u) return;
    ++cmd->dispatch_depth;
    uint32_t snap_count = cmd->observer_count;
    for (uint32_t i = 0u; i < snap_count && i < cmd->observer_count; ++i) {
        if (cmd->destroy_pending && !(flags & IM_CMD_CHANGED_DESTROYED)) break;
        im_command_observer_slot *sl = &cmd->observers[i];
        /* Destruction is the last notification. Even a subscriber added
           by the retiring handler must release its command reference. */
        if (!sl->active || !sl->fn ||
            (sl->added_during_dispatch && !(flags & IM_CMD_CHANGED_DESTROYED))) continue;
        sl->fn(cmd, flags, sl->ctx);
    }
    --cmd->dispatch_depth;
    cmd_compact_and_finish(cmd);
}

void im_command_init(im_command *cmd, im_allocator alloc) {
    if (!cmd) return;
    cmd_zero(cmd, sizeof(*cmd));
    cmd->alloc = alloc;
    cmd->standard_kind = IM_STD_CMD_NONE;
    cmd->icon = IM_ICON_NONE;
    cmd->enabled = true;
    cmd->next_observer_id = 1u;
}

bool im_command_init_standard(im_command *cmd, im_allocator alloc, im_standard_command_kind kind) {
    if (!cmd || (uint32_t)kind >= (uint32_t)IM_STD_CMD_COUNT) return false;
    im_command_init(cmd, alloc);
    cmd->standard_kind = kind;

    const char *lbl = "";
    const char *desc = "";
    const char *ak = "";
    im_icon_id ic = IM_ICON_NONE;
    im_key_chord ks[2] = { {0u, 0u}, {0u, 0u} };
    uint32_t kc = 0u;

    switch (kind) {
        case IM_STD_CMD_NONE:
            break;
        case IM_STD_CMD_CUT:
            lbl = IM_STR_CMD_CUT_LABEL; desc = IM_STR_CMD_CUT_DESC; ak = IM_STR_CMD_CUT_ACCESS_KEY;
            ic = IM_ICON_CUT; ks[0] = (im_key_chord){ 'X', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_COPY:
            lbl = IM_STR_CMD_COPY_LABEL; desc = IM_STR_CMD_COPY_DESC; ak = IM_STR_CMD_COPY_ACCESS_KEY;
            ic = IM_ICON_COPY; ks[0] = (im_key_chord){ 'C', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_PASTE:
            lbl = IM_STR_CMD_PASTE_LABEL; desc = IM_STR_CMD_PASTE_DESC; ak = IM_STR_CMD_PASTE_ACCESS_KEY;
            ic = IM_ICON_PASTE; ks[0] = (im_key_chord){ 'V', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_SELECT_ALL:
            lbl = IM_STR_CMD_SELECT_ALL_LABEL; desc = IM_STR_CMD_SELECT_ALL_DESC; ak = IM_STR_CMD_SELECT_ALL_ACCESS;
            ic = IM_ICON_SELECT_ALL; ks[0] = (im_key_chord){ 'A', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_DELETE:
            lbl = IM_STR_CMD_DELETE_LABEL; desc = IM_STR_CMD_DELETE_DESC; ak = IM_STR_CMD_DELETE_ACCESS_KEY;
            ic = IM_ICON_DELETE; ks[0] = (im_key_chord){ 0x2Eu /* VK_DELETE */, 0u }; kc = 1u;
            break;
        case IM_STD_CMD_FORWARD:
            lbl = IM_STR_CMD_FORWARD_LABEL; desc = IM_STR_CMD_FORWARD_DESC; ak = IM_STR_CMD_FORWARD_ACCESS_KEY;
            ic = IM_ICON_FORWARD; kc = 0u;
            break;
        case IM_STD_CMD_BACKWARD:
            lbl = IM_STR_CMD_BACKWARD_LABEL; desc = IM_STR_CMD_BACKWARD_DESC; ak = IM_STR_CMD_BACKWARD_ACCESS;
            ic = IM_ICON_BACK; kc = 0u;
            break;
        case IM_STD_CMD_UNDO:
            lbl = IM_STR_CMD_UNDO_LABEL; desc = IM_STR_CMD_UNDO_DESC; ak = IM_STR_CMD_UNDO_ACCESS_KEY;
            ic = IM_ICON_UNDO; ks[0] = (im_key_chord){ 'Z', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_REDO:
            lbl = IM_STR_CMD_REDO_LABEL; desc = IM_STR_CMD_REDO_DESC; ak = IM_STR_CMD_REDO_ACCESS_KEY;
            ic = IM_ICON_REDO; ks[0] = (im_key_chord){ 'Y', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_SHARE:
            lbl = IM_STR_CMD_SHARE_LABEL; desc = IM_STR_CMD_SHARE_DESC; ak = IM_STR_CMD_SHARE_ACCESS_KEY;
            ic = IM_ICON_SHARE; kc = 0u;
            break;
        case IM_STD_CMD_SAVE:
            lbl = IM_STR_CMD_SAVE_LABEL; desc = IM_STR_CMD_SAVE_DESC; ak = IM_STR_CMD_SAVE_ACCESS_KEY;
            ic = IM_ICON_SAVE; ks[0] = (im_key_chord){ 'S', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_PAUSE:
            lbl = IM_STR_CMD_PAUSE_LABEL; desc = IM_STR_CMD_PAUSE_DESC; ak = IM_STR_CMD_PAUSE_ACCESS_KEY;
            ic = IM_ICON_PAUSE; kc = 0u;
            break;
        case IM_STD_CMD_PLAY:
            lbl = IM_STR_CMD_PLAY_LABEL; desc = IM_STR_CMD_PLAY_DESC; ak = IM_STR_CMD_PLAY_ACCESS_KEY;
            ic = IM_ICON_PLAY; kc = 0u;
            break;
        case IM_STD_CMD_STOP:
            lbl = IM_STR_CMD_STOP_LABEL; desc = IM_STR_CMD_STOP_DESC; ak = IM_STR_CMD_STOP_ACCESS_KEY;
            ic = IM_ICON_STOP; kc = 0u;
            break;
        case IM_STD_CMD_OPEN:
            lbl = IM_STR_CMD_OPEN_LABEL; desc = IM_STR_CMD_OPEN_DESC; ak = IM_STR_CMD_OPEN_ACCESS_KEY;
            ic = IM_ICON_OPEN_FOLDER_HORIZONTAL; ks[0] = (im_key_chord){ 'O', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        case IM_STD_CMD_CLOSE:
            lbl = IM_STR_CMD_CLOSE_LABEL; desc = IM_STR_CMD_CLOSE_DESC; ak = IM_STR_CMD_CLOSE_ACCESS_KEY;
            ic = IM_ICON_DISMISS; ks[0] = (im_key_chord){ 'W', IM_INPUT_MOD_CTRL }; kc = 1u;
            break;
        default:
            return false;
    }

    (void)cmd_copy_str(cmd->label, sizeof(cmd->label), lbl);
    (void)cmd_copy_str(cmd->description, sizeof(cmd->description), desc);
    (void)cmd_copy_str(cmd->access_key, sizeof(cmd->access_key), ak);
    cmd->icon = ic;
    cmd->key_count = kc;
    for (uint32_t i = 0u; i < kc; ++i) cmd->keys[i] = ks[i];
    return true;
}

void im_command_destroy(im_command *cmd) {
    if (!cmd) return;
    if (cmd->destroy_pending) return;
    cmd->destroy_pending = true;
    cmd->enabled = false;
    cmd->exec_fn = NULL;
    cmd->can_exec_fn = NULL;
    if (cmd->dispatch_depth == 0u) {
        cmd->destroyed_notified = true;
        cmd_notify(cmd, IM_CMD_CHANGED_DESTROYED);
        cmd_compact_and_finish(cmd);
    }
}

bool im_command_set_label(im_command *cmd, const char *utf8) {
    if (!cmd || cmd->destroy_pending) return false;
    if (cmd_streq(cmd->label, utf8)) return true;
    if (!cmd_copy_str(cmd->label, sizeof(cmd->label), utf8)) return false;
    cmd_notify(cmd, IM_CMD_CHANGED_LABEL);
    return true;
}

bool im_command_set_description(im_command *cmd, const char *utf8) {
    if (!cmd || cmd->destroy_pending) return false;
    if (cmd_streq(cmd->description, utf8)) return true;
    if (!cmd_copy_str(cmd->description, sizeof(cmd->description), utf8)) return false;
    cmd_notify(cmd, IM_CMD_CHANGED_DESCRIPTION);
    return true;
}

bool im_command_set_icon(im_command *cmd, im_icon_id icon) {
    if (!cmd || cmd->destroy_pending) return false;
    if (cmd->icon == icon) return true;
    cmd->icon = icon;
    cmd_notify(cmd, IM_CMD_CHANGED_ICON);
    return true;
}

bool im_command_set_access_key(im_command *cmd, const char *access_key) {
    if (!cmd || cmd->destroy_pending) return false;
    if (cmd_streq(cmd->access_key, access_key)) return true;
    if (!cmd_copy_str(cmd->access_key, sizeof(cmd->access_key), access_key)) return false;
    cmd_notify(cmd, IM_CMD_CHANGED_ACCESS_KEY);
    return true;
}

bool im_command_set_keys(im_command *cmd, const im_key_chord *keys, uint32_t count) {
    if (!cmd || cmd->destroy_pending || count > IM_COMMAND_MAX_KEYS) return false;
    if (count > 0u && !keys) return false;
    bool same = (cmd->key_count == count);
    for (uint32_t i = 0u; same && i < count; ++i) {
        if (cmd->keys[i].key != keys[i].key || cmd->keys[i].modifiers != keys[i].modifiers) same = false;
    }
    if (same) return true;
    cmd->key_count = count;
    for (uint32_t i = 0u; i < count; ++i) cmd->keys[i] = keys[i];
    for (uint32_t i = count; i < IM_COMMAND_MAX_KEYS; ++i) cmd->keys[i] = (im_key_chord){ 0u, 0u };
    cmd_notify(cmd, IM_CMD_CHANGED_KEYS);
    return true;
}

void im_command_set_enabled(im_command *cmd, bool enabled) {
    if (!cmd || cmd->destroy_pending || cmd->enabled == enabled) return;
    cmd->enabled = enabled;
    cmd_notify(cmd, IM_CMD_CHANGED_ENABLED | IM_CMD_CHANGED_CAN_EXECUTE);
}

void im_command_set_checkable(im_command *cmd, bool checkable) {
    if (!cmd || cmd->destroy_pending || cmd->checkable == checkable) return;
    cmd->checkable = checkable;
    if (!checkable && cmd->checked) {
        cmd->checked = false;
        cmd_notify(cmd, IM_CMD_CHANGED_CHECKED);
    }
}

void im_command_set_checked(im_command *cmd, bool checked) {
    if (!cmd || cmd->destroy_pending || cmd->checked == checked) return;
    cmd->checked = checked;
    if (checked) cmd->checkable = true;
    cmd_notify(cmd, IM_CMD_CHANGED_CHECKED);
}

void im_command_set_handlers(im_command *cmd, im_command_exec_fn exec_fn, IM_CONTEXT void *exec_ctx,
                             im_command_can_exec_fn can_exec_fn, IM_CONTEXT void *can_exec_ctx) {
    if (!cmd || cmd->destroy_pending) return;
    cmd->exec_fn = exec_fn;
    cmd->exec_ctx = exec_ctx;
    cmd->can_exec_fn = can_exec_fn;
    cmd->can_exec_ctx = can_exec_ctx;
    cmd_notify(cmd, IM_CMD_CHANGED_CAN_EXECUTE);
}

bool im_command_can_execute(const im_command *cmd, void *param) {
    if (!cmd || cmd->destroy_pending || !cmd->enabled) return false;
    if (cmd->can_exec_fn) return cmd->can_exec_fn(cmd, param, cmd->can_exec_ctx);
    return true;
}

void im_command_notify_can_execute_changed(im_command *cmd) {
    if (!cmd || cmd->destroy_pending) return;
    cmd_notify(cmd, IM_CMD_CHANGED_CAN_EXECUTE);
}

bool im_command_execute(im_command *cmd, void *param) {
    if (!cmd || cmd->destroy_pending) return false;
    ++cmd->dispatch_depth;
    bool ok = im_command_can_execute(cmd, param);
    /* Revalidate enabled/destroy_pending in case can_exec_fn mutated cmd. */
    if (!ok || !cmd->enabled || cmd->destroy_pending || !cmd->exec_fn) {
        --cmd->dispatch_depth;
        cmd_compact_and_finish(cmd);
        return false;
    }
    im_command_exec_fn fn = cmd->exec_fn;
    void *ctx = cmd->exec_ctx;
    fn(cmd, param, ctx);
    --cmd->dispatch_depth;
    cmd_compact_and_finish(cmd);
    return true;
}

uint32_t im_command_add_observer(im_command *cmd, im_command_observer_fn fn, IM_CONTEXT void *ctx) {
    if (!cmd || cmd->destroy_pending || !fn) return 0u;
    if (cmd->observer_count == cmd->observer_cap) {
        if (!cmd->alloc.alloc) return 0u;
        uint32_t new_cap = (cmd->observer_cap == 0u) ? 4u : (cmd->observer_cap * 2u);
        if (new_cap < cmd->observer_cap) return 0u;
        size_t old_bytes = (size_t)cmd->observer_cap * sizeof(im_command_observer_slot);
        size_t new_bytes = (size_t)new_cap * sizeof(im_command_observer_slot);
        im_command_observer_slot *next = NULL;
        if (cmd->alloc.realloc && cmd->observers) {
            next = (im_command_observer_slot *)cmd->alloc.realloc(cmd->alloc.ctx, cmd->observers, old_bytes, new_bytes);
        } else {
            next = (im_command_observer_slot *)cmd->alloc.alloc(cmd->alloc.ctx, new_bytes);
            if (next && cmd->observers) {
                for (uint32_t i = 0u; i < cmd->observer_count; ++i) next[i] = cmd->observers[i];
                if (cmd->alloc.free) cmd->alloc.free(cmd->alloc.ctx, cmd->observers, old_bytes);
            }
        }
        if (!next) return 0u;
        cmd->observers = next;
        cmd->observer_cap = new_cap;
    }
    uint32_t id = cmd->next_observer_id++;
    if (id == 0u) id = cmd->next_observer_id++;
    im_command_observer_slot *sl = &cmd->observers[cmd->observer_count++];
    sl->fn = fn;
    sl->ctx = ctx;
    sl->id = id;
    sl->active = true;
    sl->added_during_dispatch = (cmd->dispatch_depth > 0u);
    return id;
}

bool im_command_remove_observer(im_command *cmd, uint32_t observer_id) {
    if (!cmd || observer_id == 0u) return false;
    for (uint32_t i = 0u; i < cmd->observer_count; ++i) {
        if (cmd->observers[i].active && cmd->observers[i].id == observer_id) {
            cmd->observers[i].active = false;
            cmd->observers[i].fn = NULL;
            cmd_compact_and_finish(cmd);
            return true;
        }
    }
    return false;
}

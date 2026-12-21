/* Impossible SDK: Windows UI Automation screen reader bridge over portable automation peers. Tier 1. */
#pragma once
#include <impossible/base.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declarations so <impossible/uia.h> stays self-contained across C11/C23/C++23. */
struct im_window;
struct im_peer_tree;

/* Callback invoked on the UI thread when a UI Automation client calls SetFocus on a peer.
   Return true when keyboard focus was moved to peer_id; return false if focus could not move. */
typedef bool (*im_uia_focus_request_fn)(struct im_window *window, struct im_peer_tree *tree,
                                        uint64_t peer_id, IM_CONTEXT void *ctx);

/* Attach a portable automation peer tree to a top-level window with zero idle cost.
   Does not load uiautomationcore.dll or allocate COM providers until a UIA client requests WM_GETOBJECT.
   Callers must call im_uia_detach(window) before destroying tree if tree outlives window teardown. */
bool im_uia_attach(struct im_window *window, struct im_peer_tree *tree);

/* Detach the automation peer tree from window, disconnecting any live UIA providers safely.
   Idempotent and safe to call even if no peer tree is attached or window is already closing. */
void im_uia_detach(struct im_window *window);

/* Register an optional UI-thread callback invoked when a UIA client calls Fragment::SetFocus. */
void im_uia_set_focus_callback(struct im_window *window, im_uia_focus_request_fn fn, IM_CONTEXT void *ctx);

/* Return true once a UIA client has activated the bridge on window via WM_GETOBJECT. */
bool im_uia_is_active(const struct im_window *window);

/* Return the number of currently live COM UIA provider objects associated with window's bridge. */
uint32_t im_uia_provider_count(const struct im_window *window);

/* Explicitly disconnect all live UIA providers for window (also called automatically on close/detach). */
void im_uia_disconnect_window(struct im_window *window);

#ifdef __cplusplus
}
#endif

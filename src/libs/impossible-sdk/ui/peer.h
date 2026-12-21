/* Impossible UI: portable automation peers, UIA patterns, name computation, and events. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declarations so ui/peer.h never pulls ui/tree.h transitively into control headers. */
struct im_tree;
struct im_node;

/* Generation-counted, tree-tagged automation peer handle (0 = none/invalid). */
typedef uint64_t im_peer_id;

/* Sentinel representing no automation peer. */
#define IM_PEER_NONE ((im_peer_id)0u)

/* Sentinel for unset integer metadata (position_in_set, size_of_set, level). */
#define IM_PEER_UNSET_INT ((int32_t)-1)

/* Sentinel matching IM_FIXED_AUTO for "no change" in im_peer_scroll_set_percent. */
#ifndef IM_FIXED_AUTO
#define IM_FIXED_AUTO ((im_fixed)INT32_MIN)
#endif

/* Maximum nested event dispatch depth before dropping recursive re-entrant events. */
#define IM_PEER_MAX_EVENT_DEPTH 16u

/* Maximum LabeledBy traversal depth to prevent cycles or runaway chains. */
#define IM_PEER_MAX_LABEL_DEPTH 16u

/* Maximum tree depth traversed during subtree invalidation and effective-state checks. */
#define IM_PEER_MAX_TREE_DEPTH 256u

/* Portable automation error codes returned by every peer operation. */
typedef enum im_peer_result {
    IM_PEER_OK = 0,
    IM_PEER_ERR_INVALID,
    IM_PEER_ERR_REMOVED,
    IM_PEER_ERR_UNSUPPORTED,
    IM_PEER_ERR_DISABLED,
    IM_PEER_ERR_READONLY,
    IM_PEER_ERR_OUT_OF_RANGE,
    IM_PEER_ERR_NO_MEMORY,
    IM_PEER_ERR_TREE_MISMATCH,
    IM_PEER_ERR_NOT_FOUND
} im_peer_result;

/* WinUI AutomationControlType roles. */
typedef enum im_peer_role {
    IM_ROLE_NONE = 0,
    IM_ROLE_BUTTON,
    IM_ROLE_CALENDAR,
    IM_ROLE_CHECKBOX,
    IM_ROLE_COMBOBOX,
    IM_ROLE_EDIT,
    IM_ROLE_HYPERLINK,
    IM_ROLE_IMAGE,
    IM_ROLE_LISTITEM,
    IM_ROLE_LIST,
    IM_ROLE_MENU,
    IM_ROLE_MENUBAR,
    IM_ROLE_MENUITEM,
    IM_ROLE_PROGRESSBAR,
    IM_ROLE_RADIOBUTTON,
    IM_ROLE_SCROLLBAR,
    IM_ROLE_SLIDER,
    IM_ROLE_SPINNER,
    IM_ROLE_STATUSBAR,
    IM_ROLE_TAB,
    IM_ROLE_TABITEM,
    IM_ROLE_TEXT,
    IM_ROLE_TOOLBAR,
    IM_ROLE_TOOLTIP,
    IM_ROLE_TREE,
    IM_ROLE_TREEITEM,
    IM_ROLE_CUSTOM,
    IM_ROLE_GROUP,
    IM_ROLE_THUMB,
    IM_ROLE_DATAGRID,
    IM_ROLE_DATAITEM,
    IM_ROLE_DOCUMENT,
    IM_ROLE_SPLITBUTTON,
    IM_ROLE_WINDOW,
    IM_ROLE_PANE,
    IM_ROLE_HEADER,
    IM_ROLE_HEADERITEM,
    IM_ROLE_TABLE,
    IM_ROLE_TITLEBAR,
    IM_ROLE_SEPARATOR,
    IM_ROLE_SEMANTICZOOM,
    IM_ROLE_APPBAR,
    IM_ROLE_TOGGLESWITCH
} im_peer_role;

/* Bitmask of boolean peer state flags. */
typedef enum im_peer_state_bits {
    IM_PEER_STATE_NONE = 0u,
    IM_PEER_STATE_ENABLED = 1u << 0,
    IM_PEER_STATE_FOCUSED = 1u << 1,
    IM_PEER_STATE_KEYBOARD_FOCUSABLE = 1u << 2,
    IM_PEER_STATE_OFFSCREEN = 1u << 3,
    IM_PEER_STATE_PASSWORD = 1u << 4,
    IM_PEER_STATE_REQUIRED = 1u << 5,
    IM_PEER_STATE_SELECTED = 1u << 6,
    IM_PEER_STATE_EXPANDED = 1u << 7,
    IM_PEER_STATE_READONLY = 1u << 8,
    IM_PEER_STATE_MODAL = 1u << 9,
    IM_PEER_STATE_CONTROL_ELEMENT = 1u << 10,
    IM_PEER_STATE_CONTENT_ELEMENT = 1u << 11
} im_peer_state_bits;

/* WinUI AutomationLandmarkType. */
typedef enum im_peer_landmark {
    IM_LANDMARK_NONE = 0,
    IM_LANDMARK_CUSTOM,
    IM_LANDMARK_FORM,
    IM_LANDMARK_MAIN,
    IM_LANDMARK_NAVIGATION,
    IM_LANDMARK_SEARCH
} im_peer_landmark;

/* WinUI AutomationHeadingLevel (0 = None, 1..9 = Level1..Level9). */
typedef enum im_peer_heading_level {
    IM_HEADING_NONE = 0,
    IM_HEADING_LEVEL1 = 1,
    IM_HEADING_LEVEL2 = 2,
    IM_HEADING_LEVEL3 = 3,
    IM_HEADING_LEVEL4 = 4,
    IM_HEADING_LEVEL5 = 5,
    IM_HEADING_LEVEL6 = 6,
    IM_HEADING_LEVEL7 = 7,
    IM_HEADING_LEVEL8 = 8,
    IM_HEADING_LEVEL9 = 9
} im_peer_heading_level;

/* WinUI AutomationLiveSetting. */
typedef enum im_peer_live_setting {
    IM_LIVE_OFF = 0,
    IM_LIVE_POLITE = 1,
    IM_LIVE_ASSERTIVE = 2
} im_peer_live_setting;

/* WinUI ToggleState. */
typedef enum im_peer_toggle_state {
    IM_TOGGLE_STATE_OFF = 0,
    IM_TOGGLE_STATE_ON = 1,
    IM_TOGGLE_STATE_INDETERMINATE = 2
} im_peer_toggle_state;

/* WinUI ExpandCollapseState. */
typedef enum im_peer_expand_state {
    IM_EXPAND_COLLAPSED = 0,
    IM_EXPAND_EXPANDED = 1,
    IM_EXPAND_PARTIALLY_EXPANDED = 2,
    IM_EXPAND_LEAF_NODE = 3
} im_peer_expand_state;

/* WinUI ScrollAmount. */
typedef enum im_peer_scroll_amount {
    IM_SCROLL_LARGE_DECREMENT = 0,
    IM_SCROLL_SMALL_DECREMENT = 1,
    IM_SCROLL_NO_AMOUNT = 2,
    IM_SCROLL_LARGE_INCREMENT = 3,
    IM_SCROLL_SMALL_INCREMENT = 4
} im_peer_scroll_amount;

/* WinUI WindowVisualState. */
typedef enum im_peer_window_visual_state {
    IM_WINDOW_VISUAL_NORMAL = 0,
    IM_WINDOW_VISUAL_MAXIMIZED = 1,
    IM_WINDOW_VISUAL_MINIMIZED = 2
} im_peer_window_visual_state;

/* WinUI WindowInteractionState. */
typedef enum im_peer_window_interaction_state {
    IM_WINDOW_INTERACTION_RUNNING = 0,
    IM_WINDOW_INTERACTION_CLOSING = 1,
    IM_WINDOW_INTERACTION_READY_FOR_USER_INTERACTION = 2,
    IM_WINDOW_INTERACTION_BLOCKED_BY_MODAL_WINDOW = 3,
    IM_WINDOW_INTERACTION_NOT_RESPONDING = 4
} im_peer_window_interaction_state;

/* WinUI RowOrColumnMajor for TablePattern. */
typedef enum im_peer_row_or_column_major {
    IM_TABLE_ROW_MAJOR = 0,
    IM_TABLE_COLUMN_MAJOR = 1,
    IM_TABLE_INDETERMINATE = 2
} im_peer_row_or_column_major;

/* Bitmask of supported UIA patterns (all 19 patterns from D07 T01 s8 plus Text from s9). */
typedef enum im_peer_pattern_bits {
    IM_PAT_NONE = 0u,
    IM_PAT_INVOKE = 1u << 0,
    IM_PAT_TOGGLE = 1u << 1,
    IM_PAT_VALUE = 1u << 2,
    IM_PAT_RANGE_VALUE = 1u << 3,
    IM_PAT_EXPAND_COLLAPSE = 1u << 4,
    IM_PAT_SELECTION = 1u << 5,
    IM_PAT_SELECTION_ITEM = 1u << 6,
    IM_PAT_SCROLL = 1u << 7,
    IM_PAT_SCROLL_ITEM = 1u << 8,
    IM_PAT_GRID = 1u << 9,
    IM_PAT_GRID_ITEM = 1u << 10,
    IM_PAT_TABLE = 1u << 11,
    IM_PAT_TABLE_ITEM = 1u << 12,
    IM_PAT_ITEM_CONTAINER = 1u << 13,
    IM_PAT_VIRTUALIZED_ITEM = 1u << 14,
    IM_PAT_DRAG = 1u << 15,
    IM_PAT_DROP_TARGET = 1u << 16,
    IM_PAT_WINDOW = 1u << 17,
    IM_PAT_TRANSFORM = 1u << 18,
    IM_PAT_TEXT = 1u << 19
} im_peer_pattern_bits;

/* Property identifier carried in IM_PEER_EVENT_PROPERTY_CHANGED notifications. */
typedef enum im_peer_property {
    IM_PEER_PROP_NONE = 0,
    IM_PEER_PROP_NAME,
    IM_PEER_PROP_VALUE,
    IM_PEER_PROP_TOGGLE_STATE,
    IM_PEER_PROP_EXPAND_STATE,
    IM_PEER_PROP_RANGE_VALUE,
    IM_PEER_PROP_IS_ENABLED,
    IM_PEER_PROP_IS_FOCUSED,
    IM_PEER_PROP_IS_SELECTED,
    IM_PEER_PROP_IS_OFFSCREEN,
    IM_PEER_PROP_BOUNDING_RECT,
    IM_PEER_PROP_HELP_TEXT,
    IM_PEER_PROP_ITEM_STATUS,
    IM_PEER_PROP_HEADING_LEVEL,
    IM_PEER_PROP_LANDMARK_TYPE,
    IM_PEER_PROP_LIVE_SETTING,
    IM_PEER_PROP_POSITION_IN_SET,
    IM_PEER_PROP_SIZE_OF_SET,
    IM_PEER_PROP_LEVEL,
    IM_PEER_PROP_WINDOW_VISUAL_STATE
} im_peer_property;

/* Automation event categories matching WinUI AutomationEvents. */
typedef enum im_peer_event_kind {
    IM_PEER_EVENT_INVOKE = 0,
    IM_PEER_EVENT_FOCUS_CHANGED,
    IM_PEER_EVENT_PROPERTY_CHANGED,
    IM_PEER_EVENT_SELECTION_ITEM_SELECTED,
    IM_PEER_EVENT_SELECTION_ITEM_ADDED,
    IM_PEER_EVENT_SELECTION_ITEM_REMOVED,
    IM_PEER_EVENT_SELECTION_INVALIDATED,
    IM_PEER_EVENT_TEXT_CHANGED,
    IM_PEER_EVENT_TEXT_SELECTION_CHANGED,
    IM_PEER_EVENT_STRUCTURE_CHILD_ADDED,
    IM_PEER_EVENT_STRUCTURE_CHILD_REMOVED,
    IM_PEER_EVENT_STRUCTURE_INVALIDATED,
    IM_PEER_EVENT_LIVE_REGION_CHANGED,
    IM_PEER_EVENT_NOTIFICATION,
    IM_PEER_EVENT_WINDOW_CLOSED,
    IM_PEER_EVENT_DRAG_START,
    IM_PEER_EVENT_DRAG_COMPLETE,
    IM_PEER_EVENT_DRAG_CANCEL,
    IM_PEER_EVENT_DROP_ENTER,
    IM_PEER_EVENT_DROP_LEAVE,
    IM_PEER_EVENT_DROPPED
} im_peer_event_kind;

/* WinUI AutomationNotificationKind. */
typedef enum im_peer_notification_kind {
    IM_NOTIFY_ITEM_ADDED = 0,
    IM_NOTIFY_ITEM_REMOVED = 1,
    IM_NOTIFY_ACTION_COMPLETED = 2,
    IM_NOTIFY_ACTION_ABORTED = 3,
    IM_NOTIFY_OTHER = 4
} im_peer_notification_kind;

/* WinUI AutomationNotificationProcessing. */
typedef enum im_peer_notification_processing {
    IM_NOTIFY_IMPORTANT_ALL = 0,
    IM_NOTIFY_IMPORTANT_MOST_RECENT = 1,
    IM_NOTIFY_ALL = 2,
    IM_NOTIFY_MOST_RECENT = 3,
    IM_NOTIFY_CURRENT_THEN_MOST_RECENT = 4
} im_peer_notification_processing;

/* Snapshot of RangeValuePattern properties in 16.16 fixed-point (no floating point). */
typedef struct im_peer_range_info {
    im_fixed value;
    im_fixed minimum;
    im_fixed maximum;
    im_fixed small_change;
    im_fixed large_change;
    bool is_read_only;
} im_peer_range_info;

/* Snapshot of SelectionPattern container capabilities and current selection count. */
typedef struct im_peer_selection_info {
    bool can_select_multiple;
    bool is_selection_required;
    uint32_t selected_count;
} im_peer_selection_info;

/* Snapshot of ScrollPattern viewport and scroll percentages in 16.16 fixed-point (0..100*IM_ONE). */
typedef struct im_peer_scroll_info {
    im_fixed horizontal_percent;
    im_fixed vertical_percent;
    im_fixed horizontal_view_size;
    im_fixed vertical_view_size;
    bool horizontally_scrollable;
    bool vertically_scrollable;
} im_peer_scroll_info;

/* Snapshot of GridItemPattern cell coordinates and owning grid peer. */
typedef struct im_peer_grid_item_info {
    int32_t row;
    int32_t column;
    int32_t row_span;
    int32_t column_span;
    im_peer_id containing_grid;
} im_peer_grid_item_info;

/* Snapshot of WindowPattern capabilities and visual state. */
typedef struct im_peer_window_info {
    bool can_maximize;
    bool can_minimize;
    bool is_modal;
    bool is_topmost;
    im_peer_window_visual_state visual_state;
    im_peer_window_interaction_state interaction_state;
} im_peer_window_info;

/* Snapshot of TransformPattern capabilities. */
typedef struct im_peer_transform_info {
    bool can_move;
    bool can_resize;
    bool can_rotate;
} im_peer_transform_info;

/* Snapshot of DragPattern state. */
typedef struct im_peer_drag_info {
    bool is_grabbed;
    const char *drop_effect;
    const char *const *drop_effects;
    uint32_t drop_effect_count;
} im_peer_drag_info;

/* Snapshot of DropTargetPattern state. */
typedef struct im_peer_drop_target_info {
    const char *drop_target_effect;
    const char *const *drop_target_effects;
    uint32_t drop_target_effect_count;
} im_peer_drop_target_info;

/* Event payload delivered to registered automation listeners. */
typedef struct im_peer_event {
    im_peer_event_kind kind;
    im_peer_id peer;
    im_peer_id related_peer;
    im_peer_property property;
    int64_t old_int;
    int64_t new_int;
    const char *old_text;
    size_t old_text_len;
    const char *new_text;
    size_t new_text_len;
    im_peer_notification_kind notification_kind;
    im_peer_notification_processing notification_processing;
    const char *activity_id;
    im_rect old_bounds;
    im_rect new_bounds;
    bool is_password;
} im_peer_event;

/* Automation peer tree owning generation-counted slots, listeners, and optional im_tree observer hook. */
typedef struct im_peer_tree {
    im_allocator alloc;
    uint32_t tree_token;
    struct im_peer_slot *slots;
    uint32_t slot_count;
    uint32_t slot_cap;
    uint32_t live_count;
    im_peer_id root;
    im_peer_id focused_peer;

    struct im_tree *ui_tree;
    void (*ui_detach_fn)(struct im_peer_tree *tree);
    bool ui_observer_attached;

    struct im_peer_listener *listeners;
    uint32_t listener_count;
    uint32_t listener_cap;
    uint64_t next_listener_id;
    uint32_t dispatch_depth;
    uint32_t dropped_events;
    bool listener_compact_pending;
    bool destroy_pending;
} im_peer_tree;

/* Pattern vtable implemented by a control or test fixture. All callbacks are optional. */
typedef struct im_peer_pattern_ops {
    /* Invoke */
    im_peer_result (*invoke)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    /* Toggle */
    im_peer_result (*toggle)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*get_toggle_state)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                       im_peer_toggle_state *out_state);
    /* Value */
    im_peer_result (*get_value)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                char *buf, size_t cap, size_t *out_len);
    im_peer_result (*set_value)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                const char *utf8, size_t len);
    im_peer_result (*value_is_readonly)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        bool *out_readonly);
    /* RangeValue */
    im_peer_result (*range_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                im_peer_range_info *out_info);
    im_peer_result (*range_set_value)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                      im_fixed value);
    /* ExpandCollapse */
    im_peer_result (*expand)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*collapse)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*get_expand_state)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                       im_peer_expand_state *out_state);
    /* Selection & SelectionItem */
    im_peer_result (*selection_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                    im_peer_selection_info *out_info);
    im_peer_result (*selection_get_items)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                          im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);
    im_peer_result (*selection_item_select)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*selection_item_add)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*selection_item_remove)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*selection_item_is_selected)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                                 bool *out_selected, im_peer_id *out_container);
    /* Scroll & ScrollItem */
    im_peer_result (*scroll)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                             im_peer_scroll_amount h_amt, im_peer_scroll_amount v_amt);
    im_peer_result (*scroll_set_percent)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                         im_fixed h_pct, im_fixed v_pct);
    im_peer_result (*scroll_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                 im_peer_scroll_info *out_info);
    im_peer_result (*scroll_into_view)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    /* Grid & GridItem */
    im_peer_result (*grid_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                               int32_t *out_rows, int32_t *out_cols);
    im_peer_result (*grid_get_item)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                    int32_t row, int32_t col, im_peer_id *out_item);
    im_peer_result (*grid_item_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                    im_peer_grid_item_info *out_info);
    /* Table & TableItem */
    im_peer_result (*table_get_major)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                      im_peer_row_or_column_major *out_major);
    im_peer_result (*table_get_headers)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        bool column_headers, im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);
    im_peer_result (*table_item_get_headers)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                             bool column_headers, im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);
    /* ItemContainer & VirtualizedItem */
    im_peer_result (*find_item_by_property)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                            im_peer_id start_after, im_peer_property prop,
                                            const char *value_utf8, size_t value_len, im_peer_id *out_item);
    im_peer_result (*realize)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    /* Drag & DropTarget */
    im_peer_result (*drag_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                               im_peer_drag_info *out_info);
    im_peer_result (*drop_target_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                      im_peer_drop_target_info *out_info);
    /* Window */
    im_peer_result (*window_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                 im_peer_window_info *out_info);
    im_peer_result (*window_close)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx);
    im_peer_result (*window_set_visual_state)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                              im_peer_window_visual_state state);
    /* Transform */
    im_peer_result (*transform_get)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                    im_peer_transform_info *out_info);
    im_peer_result (*transform_move)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                     im_fixed x, im_fixed y);
    im_peer_result (*transform_resize)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                       im_fixed width, im_fixed height);
    im_peer_result (*transform_rotate)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                       im_fixed degrees);
    /* Text */
    im_peer_result (*text_get_document)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                        char *buf, size_t cap, size_t *out_len);
    im_peer_result (*text_get_selection)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                         uint32_t *out_start, uint32_t *out_end);
    im_peer_result (*text_set_selection)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                         uint32_t start, uint32_t end);
    /* Drag grabbed items (optional) */
    im_peer_result (*drag_get_grabbed_items)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                             im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);
    /* Window WaitForInputIdle readiness query (optional) */
    im_peer_result (*window_wait_for_input_idle)(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                                 int32_t milliseconds, bool *out_idle);
} im_peer_pattern_ops;

/* Owned UTF-8 string buffer stored inside a peer slot (allocated via tree->alloc). */
typedef struct im_peer_str {
    char *data;
    size_t len;
} im_peer_str;

/* Internal slot backing one automation peer handle. */
typedef struct im_peer_slot {
    bool alive;
    bool retired;
    uint32_t generation;
    im_peer_role role;
    uint32_t state_flags;
    im_rect bounds;

    im_peer_id parent;
    im_peer_id first_child;
    im_peer_id last_child;
    im_peer_id prev_sibling;
    im_peer_id next_sibling;
    uint32_t child_count;

    im_peer_id labeled_by;
    struct im_node *ui_node;
    uint64_t ui_node_uid;

    /* Owned string copies (safe against caller buffer reuse or teardown). */
    im_peer_str explicit_name;
    im_peer_str header_text;
    im_peer_str content_text;
    im_peer_str tooltip_text;
    im_peer_str help_text;
    im_peer_str automation_id;
    im_peer_str class_name;
    im_peer_str inventory_id;
    im_peer_str item_status;
    im_peer_str item_type;
    im_peer_str accelerator_key;
    im_peer_str access_key;
    im_peer_str localized_landmark;

    im_peer_landmark landmark;
    im_peer_heading_level heading_level;
    int32_t position_in_set;
    int32_t size_of_set;
    int32_t level;
    im_peer_live_setting live_setting;
    bool use_tooltip_as_name_fallback;

    uint32_t pattern_mask;
    const im_peer_pattern_ops *pattern_ops;
    IM_CONTEXT void *pattern_ctx;
    void (*on_removed)(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx);
    uint64_t item_generation;
    uint32_t item_index;
} im_peer_slot;

/* Automation event listener callback signature. */
typedef void (*im_peer_listener_fn)(im_peer_tree *tree, const im_peer_event *ev, IM_CONTEXT void *ctx);

/* Registered automation event listener slot (tombstone-safe across re-entrant removal). */
typedef struct im_peer_listener {
    uint64_t id;
    bool active;
    im_peer_listener_fn fn;
    IM_CONTEXT void *ctx;
} im_peer_listener;

/* Creation descriptor for a new automation peer. */
typedef struct im_peer_desc {
    im_peer_role role;
    uint32_t state_flags;
    im_rect bounds;
    struct im_node *ui_node;
    const char *inventory_id;
    const char *automation_id;
    const char *class_name;
    const char *explicit_name;
    const char *header_text;
    size_t header_text_len;
    const char *content_text;
    size_t content_text_len;
    const char *tooltip_text;
    const char *help_text;
    int32_t position_in_set;
    int32_t size_of_set;
    int32_t level;
    uint32_t pattern_mask;
    const im_peer_pattern_ops *pattern_ops;
    IM_CONTEXT void *pattern_ctx;
    void (*on_removed)(im_peer_tree *tree, im_peer_id id, IM_CONTEXT void *ctx);
} im_peer_desc;

/* Read-only snapshot of a peer's core metadata and effective state. */
typedef struct im_peer_info {
    im_peer_id id;
    im_peer_role role;
    uint32_t state_flags;
    uint32_t effective_state_flags;
    im_rect bounds;
    im_peer_id parent;
    im_peer_id first_child;
    im_peer_id next_sibling;
    uint32_t child_count;
    im_peer_id labeled_by;
    uint32_t pattern_mask;
    im_peer_landmark landmark;
    im_peer_heading_level heading_level;
    int32_t position_in_set;
    int32_t size_of_set;
    int32_t level;
    im_peer_live_setting live_setting;
    const char *inventory_id;
    const char *automation_id;
    const char *class_name;
    const char *help_text;
    const char *item_status;
    const char *item_type;
    const char *accelerator_key;
    const char *access_key;
    const char *localized_landmark;
} im_peer_info;

/* Initialise an automation peer tree with a caller-supplied allocator. */
im_peer_result im_peer_tree_init(im_peer_tree *tree, im_allocator alloc);

/* Destroy an automation peer tree, detaching any ui_tree observer and freeing all peer storage. */
void im_peer_tree_destroy(im_peer_tree *tree);

/* Attach an im_tree observer so node detach, destroy, replace, state change, and reposition sync peers automatically. */
im_peer_result im_peer_tree_attach_ui_tree(im_peer_tree *tree, struct im_tree *ui_tree);

/* Detach any currently attached im_tree observer. */
void im_peer_tree_detach_ui_tree(im_peer_tree *tree);

/* Create a new peer under parent (IM_PEER_NONE sets tree->root if empty) and return its generation-counted handle. */
im_peer_result im_peer_create(im_peer_tree *tree, im_peer_id parent, const im_peer_desc *desc, im_peer_id *out_id);

/* Remove peer and its entire descendant subtree, bumping every slot generation and raising STRUCTURE_CHILD_REMOVED. */
im_peer_result im_peer_remove(im_peer_tree *tree, im_peer_id id);

/* Reparent a live peer under new_parent (refusing cycles and cross-tree handles). */
im_peer_result im_peer_reparent(im_peer_tree *tree, im_peer_id id, im_peer_id new_parent);

/* Move a child after a sibling, or to the front with IM_PEER_NONE. Keep its identity and focus. */
im_peer_result im_peer_move_after(im_peer_tree *tree, im_peer_id id, im_peer_id previous);

/* Return true if id resolves to a currently alive peer owned by tree. */
bool im_peer_is_alive(const im_peer_tree *tree, im_peer_id id);

/* Find the live peer currently bound to ui_node, or IM_PEER_NONE if none exists. */
im_peer_id im_peer_find_by_node(const im_peer_tree *tree, const struct im_node *ui_node);

/* Query a peer's metadata, effective ancestor-inherited enabled/offscreen/focus flags, and bounds. */
im_peer_result im_peer_get_info(const im_peer_tree *tree, im_peer_id id, im_peer_info *out_info);

/* Copy direct child handles of peer into out_children (up to cap) and write total child count to out_count. */
im_peer_result im_peer_get_children(const im_peer_tree *tree, im_peer_id id,
                                    im_peer_id *out_children, uint32_t cap, uint32_t *out_count);

/* Synchronize a peer's bounds and enabled/offscreen state from its bound im_node (raising events only on change). */
im_peer_result im_peer_sync_from_node(im_peer_tree *tree, im_peer_id id);

/* Set a peer's explicit AutomationProperties.Name, raising PROPERTY_CHANGED(NAME) only if computed name changes. */
im_peer_result im_peer_set_name(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's Header text, raising PROPERTY_CHANGED(NAME) only if computed name changes. */
im_peer_result im_peer_set_header(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's Content/Label text, raising PROPERTY_CHANGED(NAME) only if computed name changes. */
im_peer_result im_peer_set_content(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's ToolTip text and optional tooltip-as-name fallback flag. */
im_peer_result im_peer_set_tooltip(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len, bool fallback_for_name);

/* Set a peer's AutomationProperties.LabeledBy target (IM_PEER_NONE clears), refusing cross-tree handles. */
im_peer_result im_peer_set_labeled_by(im_peer_tree *tree, im_peer_id id, im_peer_id label_peer);

/* Set a peer's HelpText, raising PROPERTY_CHANGED(HELP_TEXT) once on actual change. */
im_peer_result im_peer_set_help_text(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's AutomationId string. */
im_peer_result im_peer_set_automation_id(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's source-qualified inventory id (e.g. "controls:Button"). */
im_peer_result im_peer_set_inventory_id(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's ItemStatus, ItemType, AcceleratorKey, or AccessKey metadata. */
im_peer_result im_peer_set_item_status(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's ItemType string. */
im_peer_result im_peer_set_item_type(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's AcceleratorKey string. */
im_peer_result im_peer_set_accelerator_key(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's AccessKey string. */
im_peer_result im_peer_set_access_key(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* Set a peer's landmark type and optional custom localized landmark string, raising PROPERTY_CHANGED on change. */
im_peer_result im_peer_set_landmark(im_peer_tree *tree, im_peer_id id, im_peer_landmark landmark,
                                    const char *localized_utf8, size_t localized_len);

/* Set a peer's heading level (0..9), raising PROPERTY_CHANGED(HEADING_LEVEL) on change. */
im_peer_result im_peer_set_heading_level(im_peer_tree *tree, im_peer_id id, im_peer_heading_level level);

/* Set a peer's PositionInSet, SizeOfSet, and hierarchical Level (-1 = unset), raising events only on change. */
im_peer_result im_peer_set_position_and_level(im_peer_tree *tree, im_peer_id id,
                                              int32_t position_in_set, int32_t size_of_set, int32_t level);

/* Set a peer's AutomationLiveSetting (Off, Polite, Assertive), raising PROPERTY_CHANGED(LIVE_SETTING) on change. */
im_peer_result im_peer_set_live_setting(im_peer_tree *tree, im_peer_id id, im_peer_live_setting live);

/* Set a peer's bounding rectangle, raising PROPERTY_CHANGED(BOUNDING_RECT) once on actual change. */
im_peer_result im_peer_set_bounds(im_peer_tree *tree, im_peer_id id, im_rect bounds);

/* Update a peer's state_flags bitmask, raising IS_ENABLED/IS_OFFSCREEN/IS_SELECTED property events once per change. */
im_peer_result im_peer_set_state_flags(im_peer_tree *tree, im_peer_id id, uint32_t state_flags);

/* Move automation focus to id (IM_PEER_NONE clears focus), raising FOCUS_CHANGED once when focus changes. */
im_peer_result im_peer_set_focus(im_peer_tree *tree, im_peer_id id);

/* Attach or update pattern capabilities and callbacks on a live peer. */
im_peer_result im_peer_set_patterns(im_peer_tree *tree, im_peer_id id, uint32_t pattern_mask,
                                    const im_peer_pattern_ops *ops, IM_CONTEXT void *ctx);

/* Compute the accessible name in WinUI precedence: Explicit Name -> LabeledBy -> Header -> Content -> ToolTip.
   Copies valid UTF-8 truncated on a codepoint boundary into buf (always NUL-terminated when cap > 0),
   and writes the full untruncated byte length to out_len if non-NULL. */
im_peer_result im_peer_compute_name(const im_peer_tree *tree, im_peer_id id,
                                    char *buf, size_t cap, size_t *out_len);

/* Register an automation event listener; returns a non-zero listener handle in out_listener_id. */
im_peer_result im_peer_add_listener(im_peer_tree *tree, im_peer_listener_fn fn, IM_CONTEXT void *ctx,
                                    uint64_t *out_listener_id);

/* Unregister an automation event listener by handle (safe to call from inside a listener callback). */
im_peer_result im_peer_remove_listener(im_peer_tree *tree, uint64_t listener_id);

/* Emit an automation event to all active listeners (bounded to IM_PEER_MAX_EVENT_DEPTH nested calls). */
im_peer_result im_peer_raise_event(im_peer_tree *tree, const im_peer_event *ev);

/* Emit a WinUI RaiseNotificationEvent (live announcement with kind, processing, display string, and activity id). */
im_peer_result im_peer_raise_notification(im_peer_tree *tree, im_peer_id id,
                                          im_peer_notification_kind kind,
                                          im_peer_notification_processing processing,
                                          const char *display_utf8, size_t display_len,
                                          const char *activity_id);

/* --- Pattern calls (ui/peer_patterns.c) covering all 19 D07 T01 s8 patterns + Text (s9) --- */

/* Return true if peer is alive and advertises every bit in required_mask. */
bool im_peer_supports_pattern(const im_peer_tree *tree, im_peer_id id, uint32_t required_mask);

/* InvokePattern.Invoke: invoke the control and raise IM_PEER_EVENT_INVOKE on success. */
im_peer_result im_peer_invoke(im_peer_tree *tree, im_peer_id id);

/* TogglePattern.Toggle: toggle the control and raise PROPERTY_CHANGED(TOGGLE_STATE) if state changed. */
im_peer_result im_peer_toggle(im_peer_tree *tree, im_peer_id id);

/* TogglePattern.ToggleState: query current toggle state. */
im_peer_result im_peer_get_toggle_state(im_peer_tree *tree, im_peer_id id, im_peer_toggle_state *out_state);

/* ValuePattern.Value: read current UTF-8 value into buf (codepoint-safe truncation) and untruncated length to out_len. */
im_peer_result im_peer_get_value(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len);

/* ValuePattern.SetValue: set value (refusing disabled or read-only peers) and raise PROPERTY_CHANGED(VALUE) on change. */
im_peer_result im_peer_set_value(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len);

/* ValuePattern.IsReadOnly: query whether value edits are disallowed. */
im_peer_result im_peer_value_is_readonly(im_peer_tree *tree, im_peer_id id, bool *out_readonly);

/* RangeValuePattern: read value/min/max/step/readonly in 16.16 fixed-point. */
im_peer_result im_peer_range_get(im_peer_tree *tree, im_peer_id id, im_peer_range_info *out_info);

/* RangeValuePattern.SetValue: validate range [min, max], disabled and readonly state, and raise event on change. */
im_peer_result im_peer_range_set_value(im_peer_tree *tree, im_peer_id id, im_fixed value);

/* ExpandCollapsePattern.Expand: expand peer and raise PROPERTY_CHANGED(EXPAND_STATE) on change. */
im_peer_result im_peer_expand(im_peer_tree *tree, im_peer_id id);

/* ExpandCollapsePattern.Collapse: collapse peer and raise PROPERTY_CHANGED(EXPAND_STATE) on change. */
im_peer_result im_peer_collapse(im_peer_tree *tree, im_peer_id id);

/* ExpandCollapsePattern.ExpandCollapseState: query current expand/collapse state. */
im_peer_result im_peer_get_expand_state(im_peer_tree *tree, im_peer_id id, im_peer_expand_state *out_state);

/* SelectionPattern: query container selection capabilities and count. */
im_peer_result im_peer_selection_get(im_peer_tree *tree, im_peer_id id, im_peer_selection_info *out_info);

/* SelectionPattern.GetSelection: copy selected item peer handles into out_ids. */
im_peer_result im_peer_selection_get_items(im_peer_tree *tree, im_peer_id id,
                                           im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);

/* SelectionItemPattern.Select: select item and raise SELECTION_ITEM_SELECTED on change. */
im_peer_result im_peer_selection_item_select(im_peer_tree *tree, im_peer_id id);

/* SelectionItemPattern.AddToSelection: add item to selection and raise SELECTION_ITEM_ADDED on change. */
im_peer_result im_peer_selection_item_add(im_peer_tree *tree, im_peer_id id);

/* SelectionItemPattern.RemoveFromSelection: remove item from selection and raise SELECTION_ITEM_REMOVED on change. */
im_peer_result im_peer_selection_item_remove(im_peer_tree *tree, im_peer_id id);

/* SelectionItemPattern.IsSelected / SelectionContainer: query item selection status and container handle. */
im_peer_result im_peer_selection_item_is_selected(im_peer_tree *tree, im_peer_id id,
                                                  bool *out_selected, im_peer_id *out_container);

/* ScrollPattern.Scroll: scroll horizontally and/or vertically by WinUI ScrollAmount. */
im_peer_result im_peer_scroll(im_peer_tree *tree, im_peer_id id,
                              im_peer_scroll_amount h_amt, im_peer_scroll_amount v_amt);

/* ScrollPattern.SetScrollPercent: set scroll percentages in 16.16 fixed-point ([0, 100*IM_ONE] or IM_FIXED_AUTO). */
im_peer_result im_peer_scroll_set_percent(im_peer_tree *tree, im_peer_id id, im_fixed h_pct, im_fixed v_pct);

/* ScrollPattern: query scroll percentages, view sizes, and scrollability flags. */
im_peer_result im_peer_scroll_get(im_peer_tree *tree, im_peer_id id, im_peer_scroll_info *out_info);

/* ScrollItemPattern.ScrollIntoView: scroll owning container so peer is visible. */
im_peer_result im_peer_scroll_into_view(im_peer_tree *tree, im_peer_id id);

/* GridPattern: query RowCount and ColumnCount. */
im_peer_result im_peer_grid_get(im_peer_tree *tree, im_peer_id id, int32_t *out_rows, int32_t *out_cols);

/* GridPattern.GetItem: retrieve cell peer at (row, col), returning IM_PEER_ERR_OUT_OF_RANGE if out of bounds. */
im_peer_result im_peer_grid_get_item(im_peer_tree *tree, im_peer_id id, int32_t row, int32_t col, im_peer_id *out_item);

/* GridItemPattern: query row, column, spans, and containing grid handle. */
im_peer_result im_peer_grid_item_get(im_peer_tree *tree, im_peer_id id, im_peer_grid_item_info *out_info);

/* TablePattern.RowOrColumnMajor: query table major traversal order. */
im_peer_result im_peer_table_get_major(im_peer_tree *tree, im_peer_id id, im_peer_row_or_column_major *out_major);

/* TablePattern.GetColumnHeaders / GetRowHeaders: query header peer handles. */
im_peer_result im_peer_table_get_headers(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                         im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);

/* TableItemPattern.GetColumnHeaderItems / GetRowHeaderItems: query header peers for a table cell. */
im_peer_result im_peer_table_item_get_headers(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);

/* ItemContainerPattern.FindItemByProperty: locate an item (realized or virtualized) matching prop/value. */
im_peer_result im_peer_find_item_by_property(im_peer_tree *tree, im_peer_id id, im_peer_id start_after,
                                             im_peer_property prop, const char *value_utf8, size_t value_len,
                                             im_peer_id *out_item);

/* VirtualizedItemPattern.Realize: realize a virtualized item into view/memory. */
im_peer_result im_peer_realize(im_peer_tree *tree, im_peer_id id);

/* DragPattern: query grab state and drop effect. */
im_peer_result im_peer_drag_get(im_peer_tree *tree, im_peer_id id, im_peer_drag_info *out_info);

/* DragPattern.GetGrabbedItems: copy grabbed peer handles into out_ids. */
im_peer_result im_peer_drag_get_grabbed_items(im_peer_tree *tree, im_peer_id id,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count);

/* DropTargetPattern: query drop target effect. */
im_peer_result im_peer_drop_target_get(im_peer_tree *tree, im_peer_id id, im_peer_drop_target_info *out_info);

/* WindowPattern: query window modal/maximize/minimize/visual/interaction state. */
im_peer_result im_peer_window_get(im_peer_tree *tree, im_peer_id id, im_peer_window_info *out_info);

/* WindowPattern.WaitForInputIdle: query whether the window is ready for input. */
im_peer_result im_peer_window_wait_for_input_idle(im_peer_tree *tree, im_peer_id id,
                                                  int32_t milliseconds, bool *out_idle);

/* WindowPattern.Close: close the window and raise IM_PEER_EVENT_WINDOW_CLOSED on success. */
im_peer_result im_peer_window_close(im_peer_tree *tree, im_peer_id id);

/* WindowPattern.SetWindowVisualState: change Normal/Maximized/Minimized state and raise event on change. */
im_peer_result im_peer_window_set_visual_state(im_peer_tree *tree, im_peer_id id, im_peer_window_visual_state state);

/* TransformPattern: query CanMove/CanResize/CanRotate capabilities. */
im_peer_result im_peer_transform_get(im_peer_tree *tree, im_peer_id id, im_peer_transform_info *out_info);

/* TransformPattern.Move: move peer to (x, y) in 16.16 fixed-point (refusing if !CanMove or disabled). */
im_peer_result im_peer_transform_move(im_peer_tree *tree, im_peer_id id, im_fixed x, im_fixed y);

/* TransformPattern.Resize: resize peer to (width, height) in 16.16 fixed-point (refusing negative/unsupported). */
im_peer_result im_peer_transform_resize(im_peer_tree *tree, im_peer_id id, im_fixed width, im_fixed height);

/* TransformPattern.Rotate: rotate peer by degrees in 16.16 fixed-point (refusing if !CanRotate or disabled). */
im_peer_result im_peer_transform_rotate(im_peer_tree *tree, im_peer_id id, im_fixed degrees);

/* TextPattern: read full document UTF-8 text (codepoint-safe truncation) and untruncated length. */
im_peer_result im_peer_text_get_document(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len);

/* TextPattern: read current UTF-8 byte selection range [start, end]. */
im_peer_result im_peer_text_get_selection(im_peer_tree *tree, im_peer_id id, uint32_t *out_start, uint32_t *out_end);

/* TextPattern: set selection range [start, end] and raise TEXT_SELECTION_CHANGED on change. */
im_peer_result im_peer_text_set_selection(im_peer_tree *tree, im_peer_id id, uint32_t start, uint32_t end);

#ifdef __cplusplus
}
#endif

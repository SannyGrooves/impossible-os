/* Impossible SDK: Windows UI Automation event bridge (property, structure, focus, notification). Tier 1. */
#include "uia_internal.h"
#include <string.h>

static SAFEARRAY *make_bounds_safearray(const im_uia_bridge *b, im_rect dip) {
    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok) return NULL;
    struct UiaRect rc;
    im_uia_dip_rect_to_screen(b, dip, &rc);
    double vals[4] = { rc.left, rc.top, rc.width, rc.height };
    SAFEARRAY *sa = api->sa_create_vec(VT_R8, 0, 4u);
    if (!sa) return NULL;
    for (LONG i = 0; i < 4; i++) {
        if (FAILED(api->sa_put(sa, &i, &vals[i]))) {
            api->sa_destroy(sa);
            return NULL;
        }
    }
    return sa;
}

static void free_variant_owned(const im_uia_api *api, VARIANT *v) {
    if (!api || !v) return;
    if (v->vt == VT_BSTR && v->bstrVal) {
        api->sys_free(v->bstrVal);
    } else if ((v->vt & VT_ARRAY) != 0 && v->parray) {
        api->sa_destroy(v->parray);
    }
    v->vt = VT_EMPTY;
}

static PROPERTYID peer_prop_to_uia(im_peer_property p) {
    switch (p) {
    case IM_PEER_PROP_NAME:               return UIA_NamePropertyId;
    case IM_PEER_PROP_HELP_TEXT:          return UIA_HelpTextPropertyId;
    case IM_PEER_PROP_ITEM_STATUS:        return UIA_ItemStatusPropertyId;
    case IM_PEER_PROP_IS_ENABLED:         return UIA_IsEnabledPropertyId;
    case IM_PEER_PROP_IS_FOCUSED:         return UIA_HasKeyboardFocusPropertyId;
    case IM_PEER_PROP_IS_OFFSCREEN:       return UIA_IsOffscreenPropertyId;
    case IM_PEER_PROP_IS_SELECTED:        return UIA_SelectionItemIsSelectedPropertyId;
    case IM_PEER_PROP_VALUE:              return UIA_ValueValuePropertyId;
    case IM_PEER_PROP_RANGE_VALUE:        return UIA_RangeValueValuePropertyId;
    case IM_PEER_PROP_TOGGLE_STATE:       return UIA_ToggleToggleStatePropertyId;
    case IM_PEER_PROP_EXPAND_STATE:       return UIA_ExpandCollapseExpandCollapseStatePropertyId;
    case IM_PEER_PROP_BOUNDING_RECT:      return UIA_BoundingRectanglePropertyId;
    case IM_PEER_PROP_LANDMARK_TYPE:      return UIA_LandmarkTypePropertyId;
    case IM_PEER_PROP_HEADING_LEVEL:      return UIA_HeadingLevelPropertyId;
    case IM_PEER_PROP_POSITION_IN_SET:    return UIA_PositionInSetPropertyId;
    case IM_PEER_PROP_SIZE_OF_SET:        return UIA_SizeOfSetPropertyId;
    case IM_PEER_PROP_LEVEL:              return UIA_LevelPropertyId;
    case IM_PEER_PROP_LIVE_SETTING:       return UIA_LiveSettingPropertyId;
    case IM_PEER_PROP_WINDOW_VISUAL_STATE:return UIA_WindowWindowVisualStatePropertyId;
    default:                              return 0;
    }
}

void im_uia_peer_listener(im_peer_tree *tree, const im_peer_event *ev, IM_CONTEXT void *ctx) {
    im_uia_bridge *b = (im_uia_bridge *)ctx;
    if (!b || !ev || !tree) return;

    /* Gate on bridge alive + activated + UiaClientsAreListening() so idle programs load zero DLLs. */
    AcquireSRWLockExclusive(&b->lock);
    bool active = b->alive && b->activated && b->tree == tree;
    uint64_t win_id = b->window_instance_id;
    ReleaseSRWLockExclusive(&b->lock);
    if (!active) return;

    const im_uia_api *api = im_uia_get_api();
    if (!api || !api->ok || !api->clients_listening()) return;

    im_peer_id target = ev->peer;
    if (target == IM_PEER_NONE) return;
    bool is_root = (target == tree->root);
    im_uia_provider *prov = im_uia_provider_create(b, target, is_root);
    if (!prov) return;

    switch (ev->kind) {
    case IM_PEER_EVENT_FOCUS_CHANGED: {
        HRESULT hr_fc = api->raise_event(&prov->simple, UIA_AutomationFocusChangedEventId);
#ifdef IM_UIA_TEST_HOOKS
        if (SUCCEEDED(hr_fc)) im_uia_test_record_focus_event();
#else
        (void)hr_fc;
#endif
        VARIANT vf, vt;
        vf.vt = VT_BOOL; vf.boolVal = VARIANT_FALSE;
        vt.vt = VT_BOOL; vt.boolVal = VARIANT_TRUE;
        (void)api->raise_prop(&prov->simple, UIA_HasKeyboardFocusPropertyId, vf, vt);
        if (ev->related_peer != IM_PEER_NONE && im_peer_is_alive(tree, ev->related_peer)) {
            im_uia_provider *op = im_uia_provider_create(b, ev->related_peer, ev->related_peer == tree->root);
            if (op) {
                (void)api->raise_prop(&op->simple, UIA_HasKeyboardFocusPropertyId, vt, vf);
                im_uia_prov_release(op);
            }
        }
        break;
    }
    case IM_PEER_EVENT_INVOKE:
        (void)api->raise_event(&prov->simple, UIA_Invoke_InvokedEventId);
        break;
    case IM_PEER_EVENT_SELECTION_ITEM_SELECTED:
        (void)api->raise_event(&prov->simple, UIA_SelectionItem_ElementSelectedEventId);
        break;
    case IM_PEER_EVENT_SELECTION_ITEM_ADDED:
        (void)api->raise_event(&prov->simple, UIA_SelectionItem_ElementAddedToSelectionEventId);
        break;
    case IM_PEER_EVENT_SELECTION_ITEM_REMOVED:
        (void)api->raise_event(&prov->simple, UIA_SelectionItem_ElementRemovedFromSelectionEventId);
        break;
    case IM_PEER_EVENT_WINDOW_CLOSED:
        (void)api->raise_event(&prov->simple, UIA_Window_WindowClosedEventId);
        break;
    case IM_PEER_EVENT_STRUCTURE_CHILD_ADDED:
        /* Per MSDN UiaRaiseStructureChangedEvent, runtime ID is NULL for all types except ChildRemoved. */
        (void)api->raise_struct(&prov->simple, StructureChangeType_ChildAdded, NULL, 0);
        break;
    case IM_PEER_EVENT_STRUCTURE_CHILD_REMOVED: {
        /* Derive runtime ID directly from related_peer handle so removed peers still carry exact identity. */
        im_peer_id rel = (ev->related_peer != IM_PEER_NONE) ? ev->related_peer : target;
        int rtid[5];
        rtid[0] = UiaAppendRuntimeId;
        rtid[1] = (int)(uint32_t)(win_id & 0xFFFFFFFFu);
        rtid[2] = (int)(uint32_t)(win_id >> 32);
        rtid[3] = (int)(uint32_t)(rel & 0xFFFFFFFFu);
        rtid[4] = (int)(uint32_t)(rel >> 32);
        (void)api->raise_struct(&prov->simple, StructureChangeType_ChildRemoved, rtid, 5);
        break;
    }
    case IM_PEER_EVENT_NOTIFICATION:
        if (api->raise_notify) {
            BSTR disp = im_uia_utf8_to_bstr(ev->new_text, ev->new_text_len);
            BSTR act = im_uia_utf8_to_bstr(ev->activity_id, ev->activity_id ? im_uia_strlen(ev->activity_id) : 0u);
            if (disp && act) {
                (void)api->raise_notify(&prov->simple,
                                        (enum NotificationKind)ev->notification_kind,
                                        (enum NotificationProcessing)ev->notification_processing,
                                        disp, act);
#ifdef IM_UIA_TEST_HOOKS
                im_uia_test_record_notify();
#endif
            }
            if (disp) api->sys_free(disp);
            if (act) api->sys_free(act);
        }
        break;
    case IM_PEER_EVENT_PROPERTY_CHANGED: {
        PROPERTYID pid = peer_prop_to_uia(ev->property);
        if (pid == 0) break;

        /* Suppress sensitive Value payloads on password peers (fail closed if removed or flagged at production time). */
        if (ev->property == IM_PEER_PROP_VALUE) {
            if (ev->is_password) break;
            im_peer_info pi;
            if (im_peer_get_info(tree, target, &pi) != IM_PEER_OK ||
                ((pi.state_flags | pi.effective_state_flags) & IM_PEER_STATE_PASSWORD) != 0u) {
                break;
            }
        }

        VARIANT old_v, new_v;
        old_v.vt = VT_EMPTY;
        new_v.vt = VT_EMPTY;
        bool ok = true;

        switch (ev->property) {
        case IM_PEER_PROP_NAME:
        case IM_PEER_PROP_HELP_TEXT:
        case IM_PEER_PROP_ITEM_STATUS:
        case IM_PEER_PROP_VALUE:
            old_v.bstrVal = im_uia_utf8_to_bstr(ev->old_text, ev->old_text_len);
            if (old_v.bstrVal) old_v.vt = VT_BSTR;
            else ok = false;
            if (ok) {
                new_v.bstrVal = im_uia_utf8_to_bstr(ev->new_text, ev->new_text_len);
                if (new_v.bstrVal) new_v.vt = VT_BSTR;
                else ok = false;
            }
            break;
        case IM_PEER_PROP_IS_ENABLED:
        case IM_PEER_PROP_IS_FOCUSED:
        case IM_PEER_PROP_IS_OFFSCREEN:
        case IM_PEER_PROP_IS_SELECTED:
            old_v.vt = VT_BOOL; old_v.boolVal = ev->old_int ? VARIANT_TRUE : VARIANT_FALSE;
            new_v.vt = VT_BOOL; new_v.boolVal = ev->new_int ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case IM_PEER_PROP_RANGE_VALUE:
            old_v.vt = VT_R8; old_v.dblVal = im_uia_fixed_to_double((im_fixed)ev->old_int);
            new_v.vt = VT_R8; new_v.dblVal = im_uia_fixed_to_double((im_fixed)ev->new_int);
            break;
        case IM_PEER_PROP_BOUNDING_RECT:
            old_v.parray = make_bounds_safearray(b, ev->old_bounds);
            if (old_v.parray) old_v.vt = VT_R8 | VT_ARRAY;
            else ok = false;
            if (ok) {
                new_v.parray = make_bounds_safearray(b, ev->new_bounds);
                if (new_v.parray) new_v.vt = VT_R8 | VT_ARRAY;
                else ok = false;
            }
            break;
        case IM_PEER_PROP_HEADING_LEVEL:
            old_v.vt = VT_I4; old_v.lVal = (LONG)im_uia_heading_to_uia((im_peer_heading_level)ev->old_int);
            new_v.vt = VT_I4; new_v.lVal = (LONG)im_uia_heading_to_uia((im_peer_heading_level)ev->new_int);
            break;
        case IM_PEER_PROP_LANDMARK_TYPE:
            old_v.vt = VT_I4; old_v.lVal = (LONG)im_uia_landmark_to_uia((im_peer_landmark)ev->old_int);
            new_v.vt = VT_I4; new_v.lVal = (LONG)im_uia_landmark_to_uia((im_peer_landmark)ev->new_int);
            break;
        default:
            old_v.vt = VT_I4; old_v.lVal = (LONG)ev->old_int;
            new_v.vt = VT_I4; new_v.lVal = (LONG)ev->new_int;
            break;
        }
        if (ok) {
            (void)api->raise_prop(&prov->simple, pid, old_v, new_v);
        }
        free_variant_owned(api, &old_v);
        free_variant_owned(api, &new_v);
        break;
    }
    default:
        break;
    }

    im_uia_prov_release(prov);
}

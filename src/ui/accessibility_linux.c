#include "ui/accessibility.h"

#include <atk/atk.h>
#include <atk-bridge.h>
#include <string.h>

#include "ui/display_scale.h"

typedef struct ph_atk_node ph_atk_node;
typedef struct ph_atk_nodeClass ph_atk_nodeClass;

struct ph_atk_node {
    AtkObject parent;
    ph_atk_node *container;
    GPtrArray *children;
    ph_accessibility *access;
    ph_workspace_control item;
    AtkRole role;
    int index;
};

struct ph_atk_nodeClass {
    AtkObjectClass parent;
};

typedef struct { ph_atk_node parent; } ph_atk_entry;
typedef struct { ph_atk_nodeClass parent; } ph_atk_entryClass;

struct ph_accessibility {
    SDL_Window *window;
    ph_accessibility_action run_action;
    void *context;
    ph_atk_node *node;
};

static ph_atk_node *application;
static GType ph_atk_node_get_type(void);
static void action_interface(AtkActionIface *iface);
static void component_interface(AtkComponentIface *iface);
static GType ph_atk_entry_get_type(void);
static void text_interface(AtkTextIface *iface);
static void editable_text_interface(AtkEditableTextIface *iface);

G_DEFINE_TYPE_WITH_CODE(ph_atk_node, ph_atk_node, ATK_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(ATK_TYPE_ACTION, action_interface)
                        G_IMPLEMENT_INTERFACE(ATK_TYPE_COMPONENT, component_interface))
G_DEFINE_TYPE_WITH_CODE(ph_atk_entry, ph_atk_entry, ph_atk_node_get_type(),
                        G_IMPLEMENT_INTERFACE(ATK_TYPE_TEXT, text_interface)
                        G_IMPLEMENT_INTERFACE(ATK_TYPE_EDITABLE_TEXT, editable_text_interface))

static void ph_atk_entry_init(ph_atk_entry *entry)
{
    (void)entry;
}

static void ph_atk_entry_class_init(ph_atk_entryClass *class)
{
    (void)class;
}

static const gchar *node_name(AtkObject *object)
{
    ph_atk_node *node = (ph_atk_node *)object;
    return node->item.static_text && node->item.value[0] ? node->item.value : node->item.name;
}

static const gchar *node_description(AtkObject *object)
{
    ph_atk_node *node = (ph_atk_node *)object;
    return !node->item.sensitive && !node->item.static_text ? node->item.value : "";
}

static AtkRole node_role(AtkObject *object)
{
    return ((ph_atk_node *)object)->role;
}

static AtkObject *node_parent(AtkObject *object)
{
    return (AtkObject *)((ph_atk_node *)object)->container;
}

static gint children_count(AtkObject *object)
{
    GPtrArray *children = ((ph_atk_node *)object)->children;
    return children ? (gint)children->len : 0;
}

static AtkObject *ref_child(AtkObject *object, gint index)
{
    if (index < 0 || index >= children_count(object))
        return NULL;
    return g_object_ref(g_ptr_array_index(((ph_atk_node *)object)->children, index));
}

static gint index_in_parent(AtkObject *object)
{
    ph_atk_node *node = (ph_atk_node *)object;
    return node->container ? node->index : -1;
}

static bool node_visible(const ph_atk_node *node)
{
    return !node->access || !(SDL_GetWindowFlags(node->access->window) &
                              (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
}

static bool actionable(const ph_atk_node *node)
{
    return node->access && node->container && node->role != ATK_ROLE_FRAME &&
           !node->item.static_text && !node->item.disabled && node_visible(node);
}

static AtkStateSet *node_state(AtkObject *object)
{
    ph_atk_node *node = (ph_atk_node *)object;
    AtkStateSet *set = atk_state_set_new();
    if (node != application && !node->container) {
        atk_state_set_add_state(set, ATK_STATE_DEFUNCT);
        return set;
    }
    if (node_visible(node)) {
        atk_state_set_add_state(set, ATK_STATE_VISIBLE);
        if (node == application || node->role == ATK_ROLE_FRAME ||
            (node->item.bounds.w > 0 && node->item.bounds.h > 0))
            atk_state_set_add_state(set, ATK_STATE_SHOWING);
    }
    if (!node->item.disabled) {
        atk_state_set_add_state(set, ATK_STATE_ENABLED);
        atk_state_set_add_state(set, ATK_STATE_SENSITIVE);
    }
    if (actionable(node))
        atk_state_set_add_state(set, ATK_STATE_FOCUSABLE);
    if (node->item.focused)
        atk_state_set_add_state(set, ATK_STATE_FOCUSED);
    if (node->item.toggle && node->item.checked)
        atk_state_set_add_state(set, ATK_STATE_CHECKED);
    if (node->item.editable)
        atk_state_set_add_state(set, ATK_STATE_EDITABLE);
    return set;
}

static void ph_atk_node_init(ph_atk_node *node)
{
    node->index = -1;
}

static void ph_atk_node_class_init(ph_atk_nodeClass *class)
{
    AtkObjectClass *object = ATK_OBJECT_CLASS(class);
    object->get_name = node_name;
    object->get_description = node_description;
    object->get_role = node_role;
    object->get_parent = node_parent;
    object->get_n_children = children_count;
    object->ref_child = ref_child;
    object->get_index_in_parent = index_in_parent;
    object->ref_state_set = node_state;
}

static gint action_count(AtkAction *object)
{
    return actionable((ph_atk_node *)object) ? 1 : 0;
}

static const gchar *action_name(AtkAction *object, gint index)
{
    ph_atk_node *node = (ph_atk_node *)object;
    return index == 0 && actionable(node) ? (node->item.toggle ? "toggle" : "press") : NULL;
}

static gboolean run_node_action(ph_atk_node *node, bool focus_only)
{
    if (!actionable(node))
        return false;
    ph_workspace_control item = node->item;
    return node->access->run_action(node->access->context, &item, focus_only, NULL);
}

static gboolean do_action(AtkAction *object, gint index)
{
    return index == 0 && run_node_action((ph_atk_node *)object, false);
}

static void action_interface(AtkActionIface *iface)
{
    iface->get_n_actions = action_count;
    iface->get_name = action_name;
    iface->get_localized_name = action_name;
    iface->do_action = do_action;
}

static const char *entry_value(const ph_atk_node *node)
{
    return node->access && !node->item.sensitive ? node->item.value : "";
}

static gchar *entry_text(AtkText *text, gint start, gint end)
{
    const char *value = entry_value((const ph_atk_node *)text);
    gchar *valid = g_utf8_make_valid(value, -1);
    gint count = (gint)g_utf8_strlen(valid, -1);
    start = CLAMP(start, 0, count);
    end = end < 0 ? count : CLAMP(end, start, count);
    gchar *part = g_utf8_substring(valid, start, end);
    g_free(valid);
    return part;
}

static gint entry_length(AtkText *text)
{
    return (gint)g_utf8_strlen(entry_value((const ph_atk_node *)text), -1);
}

static gint entry_caret(AtkText *text)
{
    const ph_atk_node *node = (const ph_atk_node *)text;
    return (gint)g_utf8_strlen(entry_value(node), (gssize)node->item.text_cursor);
}

static void entry_set_text(AtkEditableText *entry, const gchar *value)
{
    ph_atk_node *node = (ph_atk_node *)entry;
    if (actionable(node) && !node->item.sensitive && value && g_utf8_validate(value, -1, NULL)) {
        ph_workspace_control item = node->item;
        node->access->run_action(node->access->context, &item, true, value);
    }
}

static void text_interface(AtkTextIface *iface)
{
    iface->get_text = entry_text;
    iface->get_character_count = entry_length;
    iface->get_caret_offset = entry_caret;
}

static void editable_text_interface(AtkEditableTextIface *iface)
{
    iface->set_text_contents = entry_set_text;
}

static void component_extents(AtkComponent *component, gint *x, gint *y, gint *width, gint *height,
                              AtkCoordType type)
{
    ph_atk_node *node = (ph_atk_node *)component;
    SDL_Rect bounds = {0};
    if (node->access) {
        SDL_Window *window = node->access->window;
        if (node->role == ATK_ROLE_FRAME) {
            SDL_GetWindowSize(window, &bounds.w, &bounds.h);
        } else {
            float scale = ph_display_content_scale(window);
            const SDL_Rect item = node->item.bounds;
            bounds.x = ph_display_units(item.x, scale);
            bounds.y = ph_display_units(item.y, scale);
            bounds.w = ph_display_units(item.x + item.w, scale) - bounds.x;
            bounds.h = ph_display_units(item.y + item.h, scale) - bounds.y;
        }
        if (type == ATK_XY_SCREEN) {
            int wx, wy;
            SDL_GetWindowPosition(window, &wx, &wy);
            bounds.x += wx;
            bounds.y += wy;
        }
    }
    *x = bounds.x;
    *y = bounds.y;
    *width = bounds.w;
    *height = bounds.h;
}

static gboolean grab_focus(AtkComponent *component)
{
    return run_node_action((ph_atk_node *)component, true);
}

static AtkObject *ref_at_point(AtkComponent *component, gint x, gint y, AtkCoordType type)
{
    for (int i = 0; i < children_count(ATK_OBJECT(component)); ++i) {
        AtkObject *child = ref_child(ATK_OBJECT(component), i);
        SDL_Rect box;
        component_extents(ATK_COMPONENT(child), &box.x, &box.y, &box.w, &box.h, type);
        if (SDL_PointInRect(&(SDL_Point){x, y}, &box))
            return child;
        g_object_unref(child);
    }
    return NULL;
}

static void component_interface(AtkComponentIface *iface)
{
    iface->get_extents = component_extents;
    iface->grab_focus = grab_focus;
    iface->ref_accessible_at_point = ref_at_point;
}

static ph_atk_node *make_node(AtkRole role, const char *name, ph_accessibility *access)
{
    GType type = role == ATK_ROLE_ENTRY || role == ATK_ROLE_PASSWORD_TEXT ? ph_atk_entry_get_type()
                                                                          : ph_atk_node_get_type();
    ph_atk_node *node = g_object_new(type, NULL);
    atk_object_initialize(ATK_OBJECT(node), NULL);
    node->role = role;
    node->access = access;
    SDL_strlcpy(node->item.name, name, sizeof node->item.name);
    if (role == ATK_ROLE_APPLICATION || role == ATK_ROLE_FRAME)
        node->children = g_ptr_array_new();
    return node;
}

static void insert_node(ph_atk_node *parent, ph_atk_node *node, int index)
{
    node->container = parent;
    node->index = index;
    g_ptr_array_insert(parent->children, index, node);
    for (guint i = (guint)index + 1; i < parent->children->len; ++i)
        ((ph_atk_node *)g_ptr_array_index(parent->children, i))->index = (int)i;
    g_signal_emit_by_name(parent, "children-changed::add", index, node, NULL);
}

static void remove_node(ph_atk_node *parent, int index)
{
    ph_atk_node *node = g_ptr_array_index(parent->children, index);
    g_ptr_array_remove_index(parent->children, (guint)index);
    for (guint i = (guint)index; i < parent->children->len; ++i)
        ((ph_atk_node *)g_ptr_array_index(parent->children, i))->index = (int)i;
    g_signal_emit_by_name(parent, "children-changed::remove", index, node, NULL);
    node->container = NULL;
    node->access = NULL;
    atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_DEFUNCT, true);
    g_object_unref(node);
}

static AtkObject *get_application(void)
{
    return (AtkObject *)application;
}

static const gchar *toolkit_name(void)
{
    return "Porthole SDL";
}

static const gchar *toolkit_version(void)
{
    return "2";
}

ph_accessibility *ph_accessibility_attach(SDL_Window *window, ph_accessibility_action run_action,
                                          void *context)
{
    const char *driver = SDL_GetCurrentVideoDriver();
    if (!driver || !strcmp(driver, "dummy") || !g_getenv("DBUS_SESSION_BUS_ADDRESS"))
        return NULL;
    if (!application) {
        application = make_node(ATK_ROLE_APPLICATION, "Porthole", NULL);
        AtkUtilClass *util = g_type_class_ref(ATK_TYPE_UTIL);
        util->get_root = get_application;
        util->get_toolkit_name = toolkit_name;
        util->get_toolkit_version = toolkit_version;
        g_type_class_unref(util);
        if (atk_bridge_adaptor_init(NULL, NULL) != 0) {
            g_ptr_array_unref(application->children);
            g_clear_object(&application);
            return NULL;
        }
    }
    ph_accessibility *access = g_new0(ph_accessibility, 1);
    access->window = window;
    access->run_action = run_action;
    access->context = context;
    access->node = make_node(ATK_ROLE_FRAME, "Porthole window", access);
    insert_node(application, access->node, (int)application->children->len);
    return access;
}

static AtkRole control_role(const ph_workspace_control *item)
{
    if (item->static_text)
        return ATK_ROLE_LABEL;
    if (item->editable)
        return item->sensitive ? ATK_ROLE_PASSWORD_TEXT : ATK_ROLE_ENTRY;
    return item->toggle ? ATK_ROLE_CHECK_BOX : ATK_ROLE_PUSH_BUTTON;
}

void ph_accessibility_update(ph_accessibility *access, const ph_workspace_control *controls, int count)
{
    if (!access)
        return;
    ph_atk_node *parent = access->node;
    AtkObject *object = ATK_OBJECT(parent);
    for (int i = children_count(object) - 1; i >= count; --i)
        remove_node(parent, i);
    for (int i = 0; i < count; ++i) {
        const ph_workspace_control *item = &controls[i];
        AtkRole role = control_role(item);
        ph_atk_node *node = i < children_count(object) ? g_ptr_array_index(parent->children, i) : NULL;
        if (node && (node->role != role || node->item.action != item->action ||
                     node->item.item != item->item || node->item.revision != item->revision ||
                     node->item.window_action != item->window_action ||
                     strcmp(node->item.name, item->name))) {
            remove_node(parent, i);
            node = NULL;
        }
        if (!node) {
            node = make_node(role, item->name, access);
            node->item = *item;
            insert_node(parent, node, i);
            if (item->focused)
                atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_FOCUSED, true);
            continue;
        }
        ph_workspace_control before = node->item;
        node->item = *item;
        if (before.checked != item->checked && item->toggle)
            atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_CHECKED, item->checked);
        if (before.focused != item->focused)
            atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_FOCUSED, item->focused);
        if (before.disabled != item->disabled) {
            atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_ENABLED, !item->disabled);
            atk_object_notify_state_change(ATK_OBJECT(node), ATK_STATE_SENSITIVE, !item->disabled);
        }
        if (!item->sensitive && strcmp(before.value, item->value))
            g_object_notify(G_OBJECT(node), item->static_text ? "accessible-name" : "accessible-description");
        if (item->editable && !item->sensitive) {
            if (strcmp(before.value, item->value)) {
                if (before.value[0])
                    g_signal_emit_by_name(node, "text-changed::delete", 0, (gint)g_utf8_strlen(before.value, -1));
                if (item->value[0])
                    g_signal_emit_by_name(node, "text-changed::insert", 0, entry_length(ATK_TEXT(node)));
            }
            if (before.text_cursor != item->text_cursor)
                g_signal_emit_by_name(node, "text-caret-moved", entry_caret(ATK_TEXT(node)));
        }
    }
}

void ph_accessibility_pump(ph_accessibility *access)
{
    if (access)
        for (int i = 0; i < 8 && g_main_context_iteration(NULL, FALSE); ++i) {}
}

void ph_accessibility_detach(ph_accessibility *access)
{
    if (!access)
        return;
    ph_atk_node *node = access->node;
    while (node->children->len)
        remove_node(node, (int)node->children->len - 1);
    g_ptr_array_unref(node->children);
    node->children = NULL;
    remove_node(application, node->index);
    g_free(access);
    if (!application->children->len) {
        atk_bridge_adaptor_cleanup();
        g_ptr_array_unref(application->children);
        application->children = NULL;
        g_clear_object(&application);
    }
}

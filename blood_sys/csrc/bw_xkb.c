/* Keyboard layouts and dead keys through libxkbcommon. Every function returns 0 or a positive
 * errno, and hands results back through out-parameters. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_KEYMAP (4u * 1024u * 1024u)
#define KEYMAP_XKB_V1 1u /* wl_keyboard.keymap_format */

enum { MOD_CTRL = 1, MOD_ALT = 2, MOD_SHIFT = 4, MOD_SUPER = 8 };

struct keyboard {
    struct xkb_context *context;
    struct xkb_keymap *keymap;                /* NULL until one is loaded */
    struct xkb_state *state;                  /* likewise */
    struct xkb_compose_table *compose_table;  /* NULL when the locale has none */
    struct xkb_compose_state *compose;        /* likewise */
};

static void quiet(struct xkb_context *context, enum xkb_log_level level, const char *format, va_list args) {
    (void)context;
    (void)level;
    (void)format;
    (void)args;
}

static const char *set_variable(const char *name) {
    const char *value = getenv(name);
    return value && value[0] ? value : NULL;
}

/* Dead keys are a convenience: without a table for any of the locales, keys still type. */
static void load_compose(struct keyboard *k) {
    const char *user = set_variable("LC_ALL");
    if (!user) user = set_variable("LC_CTYPE");
    if (!user) user = set_variable("LANG");
    const char *locales[] = { user, "C.UTF-8", "C" };
    for (size_t i = 0; i < sizeof locales / sizeof *locales && !k->compose_table; i++) {
        if (locales[i])
            k->compose_table = xkb_compose_table_new_from_locale(k->context, locales[i], XKB_COMPOSE_COMPILE_NO_FLAGS);
    }
    if (k->compose_table) k->compose = xkb_compose_state_new(k->compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
}

int32_t bw_xkb_new(uint64_t *out) {
    *out = 0;
    struct keyboard *k = calloc(1, sizeof *k);
    if (!k) return ENOMEM;
    k->context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!k->context) {
        /* No include path exists at all, which only matters to keymaps that include files. */
        k->context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    }
    if (!k->context) {
        free(k);
        return ENOMEM;
    }
    xkb_context_set_log_fn(k->context, quiet);
    load_compose(k);
    *out = (uint64_t)(uintptr_t)k;
    return 0;
}

void bw_xkb_reset_compose(uint64_t handle) {
    struct keyboard *k = (struct keyboard *)(uintptr_t)handle;
    if (k->compose) xkb_compose_state_reset(k->compose);
}

/* Exactly `size` bytes from the start of `fd`. Reading, unlike a mapping, cannot raise SIGBUS
 * when the file is shorter than its sender said, and it takes a private copy. */
static int32_t read_all(int fd, char *into, size_t size) {
    size_t at = 0;
    while (at < size) {
        ssize_t n = pread(fd, into + at, size - at, (off_t)at);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno;
        if (n == 0) return EINVAL;
        at += (size_t)n;
    }
    return 0;
}

/* Takes `keymap`, which may be NULL for one that did not compile, and puts it in use. */
static int32_t use_keymap(struct keyboard *k, struct xkb_keymap *keymap) {
    if (!keymap) return EINVAL;
    struct xkb_state *state = xkb_state_new(keymap);
    if (!state) {
        xkb_keymap_unref(keymap);
        return ENOMEM;
    }
    xkb_state_unref(k->state); /* NULL is fine */
    xkb_keymap_unref(k->keymap);
    k->state = state;
    k->keymap = keymap;
    return 0;
}

static int32_t replace_keymap(struct keyboard *k, int fd, uint32_t size, uint32_t format) {
    if (format != KEYMAP_XKB_V1) return ENOTSUP;
    if (size == 0 || size > MAX_KEYMAP) return EINVAL;
    char *text = malloc(size);
    if (!text) return ENOMEM;
    int32_t err = read_all(fd, text, size);
    /* The size counts a closing NUL, which is not part of the text. */
    if (!err)
        err = use_keymap(k, xkb_keymap_new_from_buffer(k->context, text, strnlen(text, size), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                       XKB_KEYMAP_COMPILE_NO_FLAGS));
    free(text);
    return err;
}

/* Takes `fd` and closes it whatever happens. A keymap that cannot be used leaves the old one. */
int32_t bw_xkb_load_keymap(uint64_t handle, int32_t fd, uint32_t size, uint32_t format) {
    int32_t err = replace_keymap((struct keyboard *)(uintptr_t)handle, fd, size, format);
    close(fd);
    bw_xkb_reset_compose(handle);
    return err;
}

/* The system's default layout, which XKB_DEFAULT_LAYOUT and its like choose. */
int32_t bw_xkb_load_default(uint64_t handle) {
    struct keyboard *k = (struct keyboard *)(uintptr_t)handle;
    int32_t err = use_keymap(k, xkb_keymap_new_from_names(k->context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS));
    bw_xkb_reset_compose(handle);
    return err;
}

void bw_xkb_update_modifiers(uint64_t handle, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    struct keyboard *k = (struct keyboard *)(uintptr_t)handle;
    if (k->state) xkb_state_update_mask(k->state, depressed, latched, locked, 0, 0, group);
}

static uint32_t modifiers(struct xkb_state *state) {
    static const struct { const char *name; uint32_t bit; } known[] = {
        { XKB_MOD_NAME_CTRL, MOD_CTRL },
        { XKB_MOD_NAME_ALT, MOD_ALT },
        { XKB_MOD_NAME_SHIFT, MOD_SHIFT },
        { XKB_MOD_NAME_LOGO, MOD_SUPER },
    };
    uint32_t bits = 0;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        if (xkb_state_mod_name_is_active(state, known[i].name, XKB_STATE_MODS_EFFECTIVE) > 0) bits |= known[i].bit;
    }
    return bits;
}

/* What `wl_keyboard.key` means now. `out` is keysym, modifiers, whether the key repeats, bytes of
 * text. Text comes only from presses, and only when it fits `cap`. A key that starts or continues
 * a dead-key sequence has keysym 0 and no text; the one that ends it has the composed character.
 * ENODATA before a keymap is loaded. */
int32_t bw_xkb_key(uint64_t handle, uint32_t wl_keycode, int32_t pressed, uint8_t *text, size_t cap, uint32_t *out) {
    struct keyboard *k = (struct keyboard *)(uintptr_t)handle;
    memset(out, 0, 4 * sizeof *out);
    if (!k->state) return ENODATA;
    if (wl_keycode > UINT32_MAX - 8) return EINVAL;
    xkb_keycode_t code = wl_keycode + 8; /* evdev to X11 */
    xkb_keysym_t sym = xkb_state_key_get_one_sym(k->state, code);
    out[0] = sym;
    out[1] = modifiers(k->state);
    out[2] = xkb_keymap_key_repeats(k->keymap, code) ? 1 : 0;
    if (!pressed) return 0;

    char utf8[64] = { 0 };
    int len = 0;
    enum xkb_compose_status status = XKB_COMPOSE_NOTHING;
    /* A shortcut is never part of a character: it ends the sequence and keeps its own meaning. */
    int typing = (out[1] & (MOD_CTRL | MOD_ALT | MOD_SUPER)) == 0;
    if (!typing) bw_xkb_reset_compose(handle);
    /* Modifier keys are ignored by a sequence and leave it as it was. */
    if (typing && k->compose && sym != XKB_KEY_NoSymbol && xkb_compose_state_feed(k->compose, sym) == XKB_COMPOSE_FEED_ACCEPTED)
        status = xkb_compose_state_get_status(k->compose);
    switch (status) {
    case XKB_COMPOSE_COMPOSING:
        out[0] = XKB_KEY_NoSymbol;
        break;
    case XKB_COMPOSE_CANCELLED:
        out[0] = XKB_KEY_NoSymbol;
        xkb_compose_state_reset(k->compose);
        break;
    case XKB_COMPOSE_COMPOSED:
        out[0] = xkb_compose_state_get_one_sym(k->compose);
        len = xkb_compose_state_get_utf8(k->compose, utf8, sizeof utf8);
        xkb_compose_state_reset(k->compose);
        break;
    case XKB_COMPOSE_NOTHING:
    default:
        len = xkb_state_key_get_utf8(k->state, code, utf8, sizeof utf8);
        break;
    }
    if (len > 0 && (size_t)len < sizeof utf8 && (size_t)len <= cap) {
        memcpy(text, utf8, (size_t)len);
        out[3] = (uint32_t)len;
    }
    return 0;
}

void bw_xkb_destroy(uint64_t handle) {
    struct keyboard *k = (struct keyboard *)(uintptr_t)handle;
    xkb_compose_state_unref(k->compose);
    xkb_compose_table_unref(k->compose_table);
    xkb_state_unref(k->state);
    xkb_keymap_unref(k->keymap);
    xkb_context_unref(k->context);
    free(k);
}

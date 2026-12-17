// SPDX-License-Identifier: Apache-2.0
/*
 * set-post-code-led: show the BIOS POST code (low 8 bits) on up to 8
 * LEDs / GPIOs. Event driven (sd-bus), no fork/exec in the hot path.
 *
 *  - LED backend : /sys/class/leds/<name>/brightness, fds opened once,
 *                  only changed bits are written.
 *  - GPIO backend: GPIO char-device uAPI v2, lines requested once,
 *                  all bits updated with a single ioctl.
 *
 * Which LED/GPIO shows which bit, and its polarity, comes from a JSON file
 * (see config.json). Without a config file the built-in defaults are used,
 * identical to the old shell script.
 *
 * Usage: set-post-code-led [-c config.json] [-b auto|led|gpio] [-v]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <json-c/json.h>
#include <linux/gpio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define MAX_BITS 8

#define RAW_SERVICE "xyz.openbmc_project.State.Boot.Raw"
#define RAW_PATH "/xyz/openbmc_project/state/boot/raw0"
#define RAW_IFACE "xyz.openbmc_project.State.Boot.Raw"
#define RAW_PROP "Value"
#define CHASSIS_PATH "/xyz/openbmc_project/state/chassis0"
#define CHASSIS_SERVICE "xyz.openbmc_project.State.Chassis"
#define CHASSIS_IFACE "xyz.openbmc_project.State.Chassis"
#define CHASSIS_PROP "CurrentPowerState"
#define CHASSIS_ON "xyz.openbmc_project.State.Chassis.PowerState.On"
#define WDT_BOOTSTATUS "/sys/class/watchdog/watchdog0/bootstatus"

#define CFG_ETC "/etc/set-post-code-led/config.json"
#define CFG_SHARE "/usr/share/set-post-code-led/config.json"

#define LOG(fmt, ...) fprintf(stderr, fmt "\n", ##__VA_ARGS__)
#define VLOG(fmt, ...)                                                         \
    do {                                                                       \
        if (g.verbose)                                                         \
            fprintf(stderr, fmt "\n", ##__VA_ARGS__);                          \
    } while (0)

enum backend { BE_AUTO, BE_LED, BE_GPIO, BE_NONE };

struct line_cfg {
    int bit;          /* which post-code bit (0 = LSB) this line shows */
    char name[96];    /* LED device name or GPIO line name */
    char chip[32];    /* GPIO only, optional: "gpiochip0" or chip label */
    bool active_low;
};

struct config {
    enum backend be;
    struct line_cfg led[MAX_BITS];
    int n_led;
    struct line_cfg gpio[MAX_BITS];
    int n_gpio;
    bool clear_on_power_on; /* all LEDs/GPIOs off when chassis goes to On */
    bool debug;             /* verbose logging, same as -v */
};

static struct {
    struct config cfg;
    const char *led_root;
    enum backend be;
    int led_fd[MAX_BITS];
    int gpio_req_fd;
    int last; /* last post code shown, -1 = unknown */
    bool chassis_on; /* last known chassis power state */
    char value_sig[64]; /* signature of the last Value variant, for logs */
    bool verbose;
} g = {.led_root = "/sys/class/leds", .be = BE_NONE, .gpio_req_fd = -1,
       .last = -1};

/* ------------------------------------------------------------------------ */
/* Configuration                                                             */
/* ------------------------------------------------------------------------ */
static void set_line(struct line_cfg *l, int bit, const char *name)
{
    memset(l, 0, sizeof(*l));
    l->bit = bit;
    snprintf(l->name, sizeof(l->name), "%s", name);
}

/* Same mapping as the old script: post_code_N / post-code-N shows bit N. */
static void load_defaults(struct config *c)
{
    static const char *const leds[MAX_BITS] = {
        "bmc:green:post_code_0", "bmc:green:post_code_1",
        "bmc:green:post_code_2", "bmc:green:post_code_3",
        "bmc:amber:post_code_4", "bmc:amber:post_code_5",
        "bmc:amber:post_code_6", "bmc:amber:post_code_7"};
    char name[32];

    memset(c, 0, sizeof(*c));
    c->be = BE_AUTO;
    c->clear_on_power_on = true;
    for (int i = 0; i < MAX_BITS; i++) {
        set_line(&c->led[i], i, leds[i]);
        snprintf(name, sizeof(name), "post-code-%d", i);
        set_line(&c->gpio[i], i, name);
    }
    c->n_led = c->n_gpio = MAX_BITS;
}

static int parse_lines(json_object *arr, const char *what, struct line_cfg *out,
                       int *n)
{
    if (!json_object_is_type(arr, json_type_array)) {
        LOG("config: \"%s\" must be an array", what);
        return -EINVAL;
    }
    size_t len = json_object_array_length(arr);
    if (len == 0 || len > MAX_BITS) {
        LOG("config: \"%s\" must have 1..%d entries", what, MAX_BITS);
        return -EINVAL;
    }

    unsigned seen = 0;
    for (size_t i = 0; i < len; i++) {
        json_object *e = json_object_array_get_idx(arr, i);
        json_object *o;
        struct line_cfg *l = &out[i];
        memset(l, 0, sizeof(*l));

        if (!json_object_is_type(e, json_type_object)) {
            LOG("config: %s[%zu] must be an object", what, i);
            return -EINVAL;
        }
        if (!json_object_object_get_ex(e, "bit", &o) ||
            !json_object_is_type(o, json_type_int)) {
            LOG("config: %s[%zu] needs integer \"bit\"", what, i);
            return -EINVAL;
        }
        l->bit = json_object_get_int(o);
        if (l->bit < 0 || l->bit >= MAX_BITS || (seen & (1u << l->bit))) {
            LOG("config: %s[%zu] bit %d out of range or duplicated", what, i,
                l->bit);
            return -EINVAL;
        }
        seen |= 1u << l->bit;

        if (!json_object_object_get_ex(e, "name", &o) ||
            !json_object_is_type(o, json_type_string) ||
            !*json_object_get_string(o)) {
            LOG("config: %s[%zu] needs string \"name\"", what, i);
            return -EINVAL;
        }
        snprintf(l->name, sizeof(l->name), "%s", json_object_get_string(o));

        if (json_object_object_get_ex(e, "chip", &o) &&
            json_object_is_type(o, json_type_string))
            snprintf(l->chip, sizeof(l->chip), "%s", json_object_get_string(o));

        if (json_object_object_get_ex(e, "active_low", &o)) {
            if (!json_object_is_type(o, json_type_boolean)) {
                LOG("config: %s[%zu] \"active_low\" must be true/false", what,
                    i);
                return -EINVAL;
            }
            l->active_low = json_object_get_boolean(o);
        }
    }
    *n = (int)len;
    return 0;
}

static int load_config(const char *path, struct config *c)
{
    json_object *root = json_object_from_file(path);
    json_object *o;

    if (!root) {
        LOG("config: cannot parse %s: %s", path, json_util_get_last_err());
        return -EINVAL;
    }

    memset(c, 0, sizeof(*c));
    c->be = BE_AUTO;
    c->clear_on_power_on = true;
    int r = 0;
    bool has_led = false, has_gpio = false;

    if (json_object_object_get_ex(root, "backend", &o)) {
        const char *s = json_object_is_type(o, json_type_string)
                            ? json_object_get_string(o)
                            : "";
        if (!strcmp(s, "auto"))
            c->be = BE_AUTO;
        else if (!strcmp(s, "led"))
            c->be = BE_LED;
        else if (!strcmp(s, "gpio"))
            c->be = BE_GPIO;
        else {
            LOG("config: \"backend\" must be auto|led|gpio");
            r = -EINVAL;
        }
    }
    if (!r && json_object_object_get_ex(root, "debug", &o)) {
        if (json_object_is_type(o, json_type_boolean)) {
            c->debug = json_object_get_boolean(o);
        } else {
            LOG("config: \"debug\" must be true/false");
            r = -EINVAL;
        }
    }
    if (!r && json_object_object_get_ex(root, "clear_on_power_on", &o)) {
        if (json_object_is_type(o, json_type_boolean)) {
            c->clear_on_power_on = json_object_get_boolean(o);
        } else {
            LOG("config: \"clear_on_power_on\" must be true/false");
            r = -EINVAL;
        }
    }
    if (!r && json_object_object_get_ex(root, "leds", &o)) {
        r = parse_lines(o, "leds", c->led, &c->n_led);
        has_led = !r;
    }
    if (!r && json_object_object_get_ex(root, "gpios", &o)) {
        r = parse_lines(o, "gpios", c->gpio, &c->n_gpio);
        has_gpio = !r;
    }
    json_object_put(root);
    if (r)
        return r;
    if (!has_led && !has_gpio) {
        LOG("config: need at least one of \"leds\" / \"gpios\"");
        return -EINVAL;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* LED (sysfs) backend                                                       */
/* ------------------------------------------------------------------------ */
static int led_open(void)
{
    for (int i = 0; i < g.cfg.n_led; i++)
        g.led_fd[i] = -1;

    for (int i = 0; i < g.cfg.n_led; i++) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s/brightness", g.led_root,
                 g.cfg.led[i].name);
        g.led_fd[i] = open(path, O_WRONLY | O_CLOEXEC);
        if (g.led_fd[i] < 0) {
            int e = errno;
            LOG("cannot open %s: %s", path, strerror(e));
            for (int j = 0; j < i; j++) {
                close(g.led_fd[j]);
                g.led_fd[j] = -1;
            }
            return -e;
        }
    }
    return 0;
}

static void led_write(uint8_t code, unsigned diff)
{
    for (int i = 0; i < g.cfg.n_led; i++) {
        const struct line_cfg *l = &g.cfg.led[i];
        if (!(diff & (1u << l->bit)))
            continue;
        char c = (((code >> l->bit) & 1) ^ l->active_low) ? '1' : '0';
        VLOG("  led %s (bit %d) <- %c%s", l->name, l->bit, c,
             l->active_low ? " (active low)" : "");
        if (pwrite(g.led_fd[i], &c, 1, 0) < 0)
            LOG("write %s failed: %s", l->name, strerror(errno));
    }
}

/* ------------------------------------------------------------------------ */
/* GPIO (char device uAPI v2) backend                                        */
/* ------------------------------------------------------------------------ */
static bool chip_matches(const struct line_cfg *l, const struct gpiochip_info *ci)
{
    return !l->chip[0] || !strcmp(l->chip, ci->name) ||
           !strcmp(l->chip, ci->label);
}

static int gpio_open(void)
{
    const int n = g.cfg.n_gpio;

    for (int c = 0; c < 32; c++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/gpiochip%d", c);
        int cfd = open(path, O_RDWR | O_CLOEXEC);
        if (cfd < 0)
            continue;

        struct gpiochip_info ci;
        memset(&ci, 0, sizeof(ci));
        if (ioctl(cfd, GPIO_GET_CHIPINFO_IOCTL, &ci) < 0) {
            close(cfd);
            continue;
        }

        uint32_t offs[MAX_BITS] = {0};
        unsigned found = 0;
        for (uint32_t l = 0; l < ci.lines; l++) {
            struct gpio_v2_line_info li;
            memset(&li, 0, sizeof(li));
            li.offset = l;
            if (ioctl(cfd, GPIO_V2_GET_LINEINFO_IOCTL, &li) < 0)
                continue;
            for (int k = 0; k < n; k++) {
                if (chip_matches(&g.cfg.gpio[k], &ci) &&
                    !strncmp(li.name, g.cfg.gpio[k].name, sizeof(li.name))) {
                    offs[k] = l;
                    found |= 1u << k;
                }
            }
        }
        if (found != (1u << n) - 1) {
            close(cfd);
            continue;
        }

        struct gpio_v2_line_request rq;
        memset(&rq, 0, sizeof(rq));
        uint64_t low_mask = 0;
        for (int k = 0; k < n; k++) {
            rq.offsets[k] = offs[k]; /* request line index k <-> cfg.gpio[k] */
            if (g.cfg.gpio[k].active_low)
                low_mask |= 1ull << k;
        }
        rq.num_lines = n;
        snprintf(rq.consumer, sizeof(rq.consumer), "set-post-code-led");
        rq.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
        rq.config.num_attrs = 1;
        rq.config.attrs[0].mask = (1ull << n) - 1;
        rq.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
        rq.config.attrs[0].attr.values = 0; /* all logically "off" */
        if (low_mask) {
            rq.config.num_attrs = 2;
            rq.config.attrs[1].mask = low_mask;
            rq.config.attrs[1].attr.id = GPIO_V2_LINE_ATTR_ID_FLAGS;
            rq.config.attrs[1].attr.flags =
                GPIO_V2_LINE_FLAG_OUTPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW;
        }

        int r = ioctl(cfd, GPIO_V2_GET_LINE_IOCTL, &rq);
        int e = errno;
        close(cfd); /* request fd stays valid */
        if (r < 0) {
            LOG("request lines on %s failed: %s", path, strerror(e));
            return -e;
        }
        g.gpio_req_fd = rq.fd;
        VLOG("GPIO backend: %s (%d lines)", path, n);
        return 0;
    }
    LOG("configured GPIO lines not all found on a single gpiochip");
    return -ENOENT;
}

static void gpio_write(uint8_t code)
{
    uint64_t bits = 0;
    for (int k = 0; k < g.cfg.n_gpio; k++)
        bits |= (uint64_t)((code >> g.cfg.gpio[k].bit) & 1) << k;

    VLOG("  gpio set values: logical 0x%02" PRIx64 " (%d lines)", bits,
         g.cfg.n_gpio);
    /* active-low is handled by the kernel (logical values) */
    struct gpio_v2_line_values v = {.bits = bits,
                                    .mask = (1ull << g.cfg.n_gpio) - 1};
    if (ioctl(g.gpio_req_fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) < 0)
        LOG("gpio set values failed: %s", strerror(errno));
}

/* ------------------------------------------------------------------------ */
static void render_post_code(uint8_t code)
{
    if (g.last == code) {
        VLOG("post code 0x%02x unchanged, skip", code);
        return;
    }
    VLOG("update LEDs: post code 0x%02x (previous %s0x%02x)", code,
         g.last < 0 ? "none " : "", g.last < 0 ? 0 : g.last);

    if (g.be == BE_LED) {
        unsigned diff = (g.last < 0) ? 0xffu : ((unsigned)g.last ^ code);
        led_write(code, diff);
    } else {
        gpio_write(code);
    }
    g.last = code;
}

/* ------------------------------------------------------------------------ */
/* D-Bus                                                                     */
/* ------------------------------------------------------------------------ */

/*
 * Read a variant holding the post code and return its low byte. Accepts:
 * uint64/32/16/byte, array of bytes (first byte), struct (tt) (first member).
 */
static int read_code_variant(sd_bus_message *m, uint8_t *out)
{
    char type;
    const char *contents;
    int r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0)
        return r;
    if (type != SD_BUS_TYPE_VARIANT)
        return -EINVAL;

    snprintf(g.value_sig, sizeof(g.value_sig), "%s", contents);
    r = sd_bus_message_enter_container(m, SD_BUS_TYPE_VARIANT, contents);
    if (r < 0)
        return r;
    r = sd_bus_message_peek_type(m, &type, &contents);
    if (r < 0)
        return r;

    switch (type) {
    case SD_BUS_TYPE_UINT64: {
        uint64_t v;
        r = sd_bus_message_read_basic(m, type, &v);
        *out = v & 0xff;
        break;
    }
    case SD_BUS_TYPE_UINT32: {
        uint32_t v;
        r = sd_bus_message_read_basic(m, type, &v);
        *out = v & 0xff;
        break;
    }
    case SD_BUS_TYPE_UINT16: {
        uint16_t v;
        r = sd_bus_message_read_basic(m, type, &v);
        *out = v & 0xff;
        break;
    }
    case SD_BUS_TYPE_BYTE: {
        uint8_t v;
        r = sd_bus_message_read_basic(m, type, &v);
        *out = v;
        break;
    }
    case SD_BUS_TYPE_ARRAY: {
        const void *p;
        size_t n;
        if (contents[0] != SD_BUS_TYPE_BYTE)
            return -EINVAL;
        r = sd_bus_message_read_array(m, SD_BUS_TYPE_BYTE, &p, &n);
        if (r >= 0) {
            if (n == 0)
                return -ENODATA;
            *out = ((const uint8_t *)p)[0];
        }
        break;
    }
    case SD_BUS_TYPE_STRUCT: {
        /*
         * As in early_vga.c: the first struct member carries the code,
         *   - uint64        (legacy format)
         *   - array of byte (new format, bytes[0] = low byte)
         * the remaining members are ignored.
         */
        char sig[64];
        const char *rest;

        snprintf(sig, sizeof(sig), "%s", contents);
        r = sd_bus_message_enter_container(m, SD_BUS_TYPE_STRUCT, sig);
        if (r < 0)
            return r;
        if (sig[0] == SD_BUS_TYPE_UINT64) {
            uint64_t v;
            r = sd_bus_message_read_basic(m, SD_BUS_TYPE_UINT64, &v);
            *out = v & 0xff;
            rest = sig + 1;
        } else if (sig[0] == SD_BUS_TYPE_ARRAY && sig[1] == SD_BUS_TYPE_BYTE) {
            const void *p;
            size_t n;
            r = sd_bus_message_read_array(m, SD_BUS_TYPE_BYTE, &p, &n);
            if (r >= 0) {
                if (n == 0)
                    return -ENODATA;
                *out = ((const uint8_t *)p)[0];
            }
            rest = sig + 2;
        } else {
            return -EINVAL;
        }
        if (r < 0)
            return r;
        if (*rest)
            r = sd_bus_message_skip(m, rest);
        if (r >= 0)
            r = sd_bus_message_exit_container(m);
        break;
    }
    default:
        return -EINVAL;
    }
    if (r < 0)
        return r;
    return sd_bus_message_exit_container(m);
}

/* PropertiesChanged(s iface, a{sv} changed, as invalidated) */
static void value_parse_failed(int r)
{
    static int fails;

    /* always visible (this is the "LED never changes" failure), but do not
     * flood the journal unless debugging */
    if (fails++ < 10 || g.verbose)
        LOG("cannot parse post code, Value signature '%s': %s", g.value_sig,
            strerror(-r));
}

static int on_props_changed(sd_bus_message *m, void *ud, sd_bus_error *err)
{
    (void)ud;
    (void)err;
    const char *iface;

    if (sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, RAW_IFACE))
        return 0;
    if (sd_bus_message_enter_container(m, SD_BUS_TYPE_ARRAY, "{sv}") < 0)
        return 0;

    while (sd_bus_message_enter_container(m, SD_BUS_TYPE_DICT_ENTRY, "sv") >
           0) {
        const char *key;
        if (sd_bus_message_read_basic(m, SD_BUS_TYPE_STRING, &key) < 0)
            return 0;
        if (!strcmp(key, RAW_PROP)) {
            uint8_t code;
            int r = read_code_variant(m, &code);
            if (r >= 0) {
                VLOG("signal: %s.%s -> 0x%02x (sig '%s')", RAW_IFACE, RAW_PROP,
                     code, g.value_sig);
                render_post_code(code);
            } else {
                value_parse_failed(r);
            }
            return 0;
        }
        VLOG("signal: %s property '%s' ignored", iface, key);
        if (sd_bus_message_skip(m, "v") < 0 ||
            sd_bus_message_exit_container(m) < 0)
            return 0;
    }
    return 0;
}

/* Read a variant holding a string (copied into buf). */
static int read_string_variant(sd_bus_message *m, char *buf, size_t len)
{
    const char *v;
    int r = sd_bus_message_enter_container(m, SD_BUS_TYPE_VARIANT, "s");
    if (r < 0)
        return r;
    r = sd_bus_message_read_basic(m, SD_BUS_TYPE_STRING, &v);
    if (r < 0)
        return r;
    snprintf(buf, len, "%s", v);
    return sd_bus_message_exit_container(m);
}

/*
 * Chassis power state changed. Clear the display only on a transition TO On
 * (not when the service starts while the host is already running, and not on
 * power off, so the last code stays visible for debugging).
 */
static void chassis_state_update(const char *state)
{
    bool on = !strcmp(state, CHASSIS_ON);

    LOG("chassis power state: %s", state);

    if (on && !g.chassis_on && g.cfg.clear_on_power_on) {
        VLOG("chassis power on: clear LEDs");
        render_post_code(0);
    }
    g.chassis_on = on;
}

static int on_chassis_changed(sd_bus_message *m, void *ud, sd_bus_error *err)
{
    (void)ud;
    (void)err;
    const char *iface;

    if (sd_bus_message_read(m, "s", &iface) < 0 || strcmp(iface, CHASSIS_IFACE))
        return 0;
    if (sd_bus_message_enter_container(m, SD_BUS_TYPE_ARRAY, "{sv}") < 0)
        return 0;

    while (sd_bus_message_enter_container(m, SD_BUS_TYPE_DICT_ENTRY, "sv") >
           0) {
        const char *key;
        if (sd_bus_message_read_basic(m, SD_BUS_TYPE_STRING, &key) < 0)
            return 0;
        if (!strcmp(key, CHASSIS_PROP)) {
            char state[128];
            if (read_string_variant(m, state, sizeof(state)) >= 0)
                chassis_state_update(state);
            return 0;
        }
        if (sd_bus_message_skip(m, "v") < 0 ||
            sd_bus_message_exit_container(m) < 0)
            return 0;
    }
    return 0;
}

/* Learn the current power state without clearing anything. */
static void read_initial_chassis_state(sd_bus *bus)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    char state[128];

    int r = sd_bus_call_method(bus, CHASSIS_SERVICE, CHASSIS_PATH,
                               "org.freedesktop.DBus.Properties", "Get", &err,
                               &reply, "ss", CHASSIS_IFACE, CHASSIS_PROP);
    if (r >= 0 && read_string_variant(reply, state, sizeof(state)) >= 0) {
        g.chassis_on = !strcmp(state, CHASSIS_ON);
        VLOG("initial chassis state: %s", state);
    } else {
        VLOG("initial chassis state unknown");
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

static void show_initial_code(sd_bus *bus)
{
    /* Same condition as the old script: only after a cold power-on. */
    FILE *f = fopen(WDT_BOOTSTATUS, "r");
    if (f) {
        int st = -1;
        if (fscanf(f, "%d", &st) != 1)
            st = -1;
        fclose(f);
        if (st != 0)
            return;
    }

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    uint8_t code;
    int r = sd_bus_call_method(bus, RAW_SERVICE, RAW_PATH,
                               "org.freedesktop.DBus.Properties", "Get", &err,
                               &reply, "ss", RAW_IFACE, RAW_PROP);
    if (r < 0) {
        LOG("get initial post code failed: %s", err.message ? err.message : "");
    } else {
        r = read_code_variant(reply, &code);
        if (r >= 0) {
            LOG("initial post code: 0x%02x", code);
            render_post_code(code);
        } else {
            value_parse_failed(r);
        }
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
}

/* ------------------------------------------------------------------------ */
int main(int argc, char **argv)
{
    const char *cfg_path = NULL;
    int override = -1;
    int opt;

    while ((opt = getopt(argc, argv, "c:b:L:vh")) != -1) {
        switch (opt) {
        case 'c':
            cfg_path = optarg;
            break;
        case 'b':
            if (!strcmp(optarg, "auto"))
                override = BE_AUTO;
            else if (!strcmp(optarg, "led"))
                override = BE_LED;
            else if (!strcmp(optarg, "gpio"))
                override = BE_GPIO;
            else
                goto usage;
            break;
        case 'L': /* LED sysfs root, for testing */
            g.led_root = optarg;
            break;
        case 'v':
            g.verbose = true;
            break;
        default:
        usage:
            fprintf(stderr,
                    "Usage: %s [-c config.json] [-b auto|led|gpio] [-v]\n",
                    argv[0]);
            return 2;
        }
    }

    /* -c > /etc > /usr/share > built-in defaults */
    struct stat st;
    if (!cfg_path && !stat(CFG_ETC, &st))
        cfg_path = CFG_ETC;
    if (!cfg_path && !stat(CFG_SHARE, &st))
        cfg_path = CFG_SHARE;
    if (cfg_path) {
        if (load_config(cfg_path, &g.cfg) < 0)
            return 1;
        LOG("config: %s", cfg_path);
    } else {
        load_defaults(&g.cfg);
        LOG("config: built-in defaults");
    }
    if (override >= 0)
        g.cfg.be = override;
    if (g.cfg.debug)
        g.verbose = true;

    /* Open outputs once. auto = LED devices if all of them exist, else GPIO. */
    if (g.cfg.be != BE_GPIO && g.cfg.n_led && led_open() == 0) {
        g.be = BE_LED;
    } else if (g.cfg.be != BE_LED && g.cfg.n_gpio && gpio_open() == 0) {
        g.be = BE_GPIO;
    } else {
        LOG("no usable output backend");
        return 1;
    }
    LOG("using %s backend", g.be == BE_LED ? "LED" : "GPIO");

    sd_bus *bus = NULL;
    int r = sd_bus_default_system(&bus);
    if (r < 0) {
        LOG("connect system bus: %s", strerror(-r));
        return 1;
    }

    /* Subscribe BEFORE reading the initial value so no update is lost. */
    r = sd_bus_add_match(bus, NULL,
                         "type='signal',"
                         "interface='org.freedesktop.DBus.Properties',"
                         "member='PropertiesChanged',"
                         "arg0namespace='" RAW_IFACE "'",
                         on_props_changed, NULL);
    if (r < 0) {
        LOG("add match: %s", strerror(-r));
        return 1;
    }

    if (g.cfg.clear_on_power_on) {
        r = sd_bus_add_match(bus, NULL,
                             "type='signal',"
                             "path='" CHASSIS_PATH "',"
                             "interface='org.freedesktop.DBus.Properties',"
                             "member='PropertiesChanged',"
                             "arg0='" CHASSIS_IFACE "'",
                             on_chassis_changed, NULL);
        if (r < 0) {
            LOG("add chassis match: %s", strerror(-r));
            return 1;
        }
        read_initial_chassis_state(bus);
    }

    show_initial_code(bus);

    for (;;) {
        r = sd_bus_process(bus, NULL);
        if (r < 0) {
            LOG("sd_bus_process: %s", strerror(-r));
            return 1; /* systemd Restart=always */
        }
        if (r > 0)
            continue;
        r = sd_bus_wait(bus, UINT64_MAX);
        if (r < 0 && r != -EINTR) {
            LOG("sd_bus_wait: %s", strerror(-r));
            return 1;
        }
    }
}

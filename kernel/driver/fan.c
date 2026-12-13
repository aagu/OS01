#include <driver/fan.h>

#include <arch/clocksource.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <fs/devfs.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time/clockevent.h>
#include <time/timer.h>

#define FAN_WRITE_MAX_BYTES 64u
#define FAN_WATCHDOG_MIN_S  5u
#define FAN_WATCHDOG_MAX_S  300u
#define FAN_NS_PER_SEC      1000000000ULL
#define FAN_NS_PER_MS       1000000ULL

struct fan_device {
    bool registered;
    bool devfs_published;
    bool retired;
    bool inverted;
    bool wd_armed;
    bool watchdog_tripped;
    const char *driver_name;
    uint32_t pwm_max;
    uint32_t freq_hz;
    uint32_t duty_pct;
    uint32_t pwm_raw;
    uint32_t watchdog_sec;
    uint32_t failsafe_duty_pct;
    uint64_t last_feed_ns;
    const struct fan_ops *ops;
    void *priv;
    spinlock_T lock;
    struct timer wd_timer;
};

static struct fan_device s_fan_dev;

void *fan_get_priv(const struct fan_device *dev)
{
    return dev ? dev->priv : NULL;
}

uint32_t fan_duty_to_raw(uint32_t duty_pct, uint32_t pwm_max, bool inverted)
{
    if (pwm_max == 0)
        return 0;
    if (duty_pct > 100u)
        duty_pct = 100u;
    uint32_t step = (duty_pct * pwm_max + 50u) / 100u;
    if (step > pwm_max)
        step = pwm_max;
    return inverted ? (pwm_max - step) : step;
}

uint32_t fan_raw_to_duty(uint32_t raw, uint32_t pwm_max, bool inverted)
{
    if (pwm_max == 0)
        return 0;
    if (raw > pwm_max)
        raw = pwm_max;
    uint32_t step = inverted ? (pwm_max - raw) : raw;
    uint32_t pct = (step * 100u + (pwm_max / 2u)) / pwm_max;
    if (pct > 100u)
        pct = 100u;
    return pct;
}

static void fan_watchdog_cb(void *data)
{
    struct fan_device *dev = (struct fan_device *)data;
    if (!dev)
        return;

    bool need_warn = false;
    bool should_rearm = false;
    uint32_t wd_sec = 0;
    uint32_t fs_duty = 100u;

    uint64_t flags = spin_lock_irqsave(&dev->lock);
    if (!dev->retired && dev->wd_armed && dev->watchdog_sec > 0u) {
        should_rearm = true;
        uint64_t now_ns = arch_clocksource_read_ns();
        uint64_t timeout_ns = (uint64_t)dev->watchdog_sec * FAN_NS_PER_SEC;
        if (!dev->watchdog_tripped &&
            now_ns >= dev->last_feed_ns &&
            (now_ns - dev->last_feed_ns) >= timeout_ns) {
            uint32_t fs_raw = fan_duty_to_raw(dev->failsafe_duty_pct,
                                              dev->pwm_max, dev->inverted);
            if (dev->ops && dev->ops->set_raw) {
                (void)dev->ops->set_raw(dev, fs_raw);
            }
            dev->pwm_raw = fs_raw;
            dev->duty_pct = dev->failsafe_duty_pct;
            dev->watchdog_tripped = true;
            need_warn = true;
            wd_sec = dev->watchdog_sec;
            fs_duty = dev->failsafe_duty_pct;
        }
    }
    spin_unlock_irqrestore(&dev->lock, flags);

    if (need_warn) {
        log_warn("[fan] watchdog timeout (%us), failsafe duty=%u%%\n",
                 (unsigned)wd_sec, (unsigned)fs_duty);
    }

    if (should_rearm) {
        /* Never call timer_rearm_if_idle() inside the callback: running==1
         * would self-deadlock. Re-arm directly via add_timer(). */
        dev->wd_timer.expire_jiffies = jiffies + OS01_TICK_HZ;
        add_timer(&dev->wd_timer);
    }
}

static bool parse_u32_strict(const char *s, uint32_t *out)
{
    if (!s || *s == '\0')
        return false;
    uint64_t val = 0;
    while (*s != '\0') {
        if (*s < '0' || *s > '9')
            return false;
        val = val * 10u + (uint64_t)(*s - '0');
        if (val > 0xFFFFFFFFULL)
            return false;
        s++;
    }
    *out = (uint32_t)val;
    return true;
}

static int fan_read_impl(struct fan_device *dev, uint64_t offset,
                         uint64_t size, void *buffer)
{
    if (!dev || !buffer)
        return -EINVAL;
    if (size == 0)
        return 0;

    const char *driver_name;
    uint32_t duty_pct, pwm_raw, pwm_max, freq_hz, wd_sec;
    bool inverted, wd_tripped, wd_armed;
    uint64_t last_feed_ns;

    uint64_t flags = spin_lock_irqsave(&dev->lock);
    if (!dev->registered) {
        spin_unlock_irqrestore(&dev->lock, flags);
        return -ENODEV;
    }
    driver_name = dev->driver_name ? dev->driver_name : "unknown";
    duty_pct = dev->duty_pct;
    pwm_raw = dev->pwm_raw;
    pwm_max = dev->pwm_max;
    freq_hz = dev->freq_hz;
    inverted = dev->inverted;
    wd_sec = dev->watchdog_sec;
    wd_tripped = dev->watchdog_tripped;
    wd_armed = dev->wd_armed;
    last_feed_ns = dev->last_feed_ns;
    spin_unlock_irqrestore(&dev->lock, flags);

    uint64_t age_ms = 0;
    if (wd_armed) {
        uint64_t now_ns = arch_clocksource_read_ns();
        if (now_ns >= last_feed_ns)
            age_ms = (now_ns - last_feed_ns) / FAN_NS_PER_MS;
    }

    char buf[256];
    int len = snprintf(buf, sizeof(buf),
                       "Version:\t1\n"
                       "Driver:\t%s\n"
                       "DutyPct:\t%u\n"
                       "PwmRaw:\t%u\n"
                       "PwmMax:\t%u\n"
                       "Inverted:\t%u\n"
                       "FreqHz:\t%u\n"
                       "WatchdogSec:\t%u\n"
                       "WatchdogTripped:\t%u\n"
                       "LastFeedAgeMs:\t%lu\n",
                       driver_name,
                       (unsigned)duty_pct,
                       (unsigned)pwm_raw,
                       (unsigned)pwm_max,
                       inverted ? 1u : 0u,
                       (unsigned)freq_hz,
                       (unsigned)wd_sec,
                       wd_tripped ? 1u : 0u,
                       (unsigned long)age_ms);
    if (len < 0)
        return -EIO;
    if ((size_t)len >= sizeof(buf))
        len = (int)(sizeof(buf) - 1u);

    if (offset >= (uint64_t)len)
        return 0;

    uint64_t avail = (uint64_t)len - offset;
    uint64_t to_copy = (avail < size) ? avail : size;
    memcpy(buffer, buf + offset, (size_t)to_copy);
    return (int)to_copy;
}

enum fan_cmd_kind {
    FAN_CMD_DUTY = 0,
    FAN_CMD_RAW,
    FAN_CMD_INVERT,
    FAN_CMD_WATCHDOG,
    FAN_CMD_FEED,
};

static int fan_parse_write_cmd(const void *buffer, uint64_t size,
                               enum fan_cmd_kind *out_kind, uint32_t *out_val)
{
    if (!buffer || size == 0 || size > FAN_WRITE_MAX_BYTES)
        return -EINVAL;

    char kbuf[FAN_WRITE_MAX_BYTES + 1u];
    memcpy(kbuf, buffer, (size_t)size);
    kbuf[size] = '\0';

    char *p = kbuf;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    size_t len = strlen(p);
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' ||
                       p[len - 1] == '\r' || p[len - 1] == '\n')) {
        p[--len] = '\0';
    }
    if (len == 0)
        return -EINVAL;

    if (strcmp(p, "feed") == 0) {
        *out_kind = FAN_CMD_FEED;
        *out_val = 0;
        return 0;
    }

    uint32_t val = 0;
    if (parse_u32_strict(p, &val)) {
        *out_kind = FAN_CMD_DUTY;
        *out_val = val;
        return 0;
    }

    char *sp = p;
    while (*sp != '\0' && *sp != ' ' && *sp != '\t')
        sp++;
    if (*sp == '\0')
        return -EINVAL;
    *sp++ = '\0';
    while (*sp == ' ' || *sp == '\t')
        sp++;

    if (!parse_u32_strict(sp, &val))
        return -EINVAL;

    if (strcmp(p, "duty") == 0) {
        *out_kind = FAN_CMD_DUTY;
    } else if (strcmp(p, "raw") == 0) {
        *out_kind = FAN_CMD_RAW;
    } else if (strcmp(p, "invert") == 0) {
        *out_kind = FAN_CMD_INVERT;
    } else if (strcmp(p, "watchdog") == 0) {
        *out_kind = FAN_CMD_WATCHDOG;
    } else {
        return -EINVAL;
    }
    *out_val = val;
    return 0;
}

static int fan_write_impl(struct fan_device *dev, uint64_t size,
                          const void *buffer)
{
    if (!dev || !buffer)
        return -EINVAL;

    enum fan_cmd_kind kind;
    uint32_t val = 0;
    int rc = fan_parse_write_cmd(buffer, size, &kind, &val);
    if (rc != 0)
        return rc;

    bool need_arm = false;
    bool need_disarm = false;
    uint64_t flags = spin_lock_irqsave(&dev->lock);

    if (!dev->registered || dev->retired) {
        spin_unlock_irqrestore(&dev->lock, flags);
        return -ENODEV;
    }

    uint64_t now_ns = arch_clocksource_read_ns();

    switch (kind) {
    case FAN_CMD_DUTY: {
        if (val > 100u) {
            rc = -EINVAL;
            break;
        }
        uint32_t raw = fan_duty_to_raw(val, dev->pwm_max, dev->inverted);
        rc = dev->ops->set_raw(dev, raw);
        if (rc == 0) {
            dev->duty_pct = val;
            dev->pwm_raw = raw;
            dev->watchdog_tripped = false;
            dev->last_feed_ns = now_ns;
            if (!dev->wd_armed && dev->watchdog_sec > 0u) {
                dev->wd_armed = true;
                need_arm = true;
            }
        }
        break;
    }
    case FAN_CMD_RAW: {
        if (val > dev->pwm_max) {
            rc = -EINVAL;
            break;
        }
        rc = dev->ops->set_raw(dev, val);
        if (rc == 0) {
            dev->pwm_raw = val;
            dev->duty_pct = fan_raw_to_duty(val, dev->pwm_max, dev->inverted);
            dev->watchdog_tripped = false;
            dev->last_feed_ns = now_ns;
            if (!dev->wd_armed && dev->watchdog_sec > 0u) {
                dev->wd_armed = true;
                need_arm = true;
            }
        }
        break;
    }
    case FAN_CMD_INVERT: {
        if (val > 1u) {
            rc = -EINVAL;
            break;
        }
        bool new_inv = (val != 0u);
        uint32_t raw = fan_duty_to_raw(dev->duty_pct, dev->pwm_max, new_inv);
        rc = dev->ops->set_raw(dev, raw);
        if (rc == 0) {
            dev->inverted = new_inv;
            dev->pwm_raw = raw;
        }
        break;
    }
    case FAN_CMD_WATCHDOG: {
        if (val != 0u &&
            (val < FAN_WATCHDOG_MIN_S || val > FAN_WATCHDOG_MAX_S)) {
            rc = -EINVAL;
            break;
        }
        dev->watchdog_sec = val;
        if (val == 0u) {
            dev->wd_armed = false;
            dev->watchdog_tripped = false;
            need_disarm = true;
        } else if (dev->wd_armed) {
            dev->last_feed_ns = now_ns;
        }
        rc = 0;
        break;
    }
    case FAN_CMD_FEED: {
        dev->last_feed_ns = now_ns;
        dev->watchdog_tripped = false;
        if (!dev->wd_armed && dev->watchdog_sec > 0u) {
            dev->wd_armed = true;
            need_arm = true;
        }
        rc = 0;
        break;
    }
    }

    spin_unlock_irqrestore(&dev->lock, flags);

    if (rc == 0) {
        if (need_arm)
            timer_rearm_if_idle(&dev->wd_timer, OS01_TICK_HZ);
        else if (need_disarm)
            del_timer(&dev->wd_timer);
        return (int)size;
    }
    return rc;
}

static int fan_devfs_read(struct vfs_node *node, uint64_t offset,
                          uint64_t size, void *buffer)
{
    struct fan_device *dev = (struct fan_device *)devfs_get_private(node);
    if (!dev)
        return -ENODEV;
    return fan_read_impl(dev, offset, size, buffer);
}

static int fan_devfs_write(struct vfs_node *node, uint64_t offset,
                           uint64_t size, void *buffer)
{
    (void)offset;
    struct fan_device *dev = (struct fan_device *)devfs_get_private(node);
    if (!dev)
        return -ENODEV;
    return fan_write_impl(dev, size, buffer);
}

static const struct devfs_ops s_fan_devfs_ops = {
    .read  = fan_devfs_read,
    .write = fan_devfs_write,
};

#ifndef OS01_HOST_TEST
static int fan_devfs_publish(void)
{
    fan_devfs_register_all();
    return 0;
}
#endif

int fan_register(const struct fan_config *cfg, struct fan_device **out_dev)
{
    if (!cfg || !cfg->ops || !cfg->ops->set_raw ||
        cfg->pwm_max == 0u || cfg->failsafe_duty_pct > 100u)
        return -EINVAL;
    if (cfg->default_watchdog_s != 0u &&
        (cfg->default_watchdog_s < FAN_WATCHDOG_MIN_S ||
         cfg->default_watchdog_s > FAN_WATCHDOG_MAX_S))
        return -EINVAL;
    if (s_fan_dev.registered)
        return -EEXIST;

    memset(&s_fan_dev, 0, sizeof(s_fan_dev));
    spin_init(&s_fan_dev.lock);
    s_fan_dev.driver_name = cfg->driver_name ? cfg->driver_name : "fan";
    s_fan_dev.pwm_max = cfg->pwm_max;
    s_fan_dev.freq_hz = cfg->freq_hz;
    s_fan_dev.inverted = cfg->default_inverted;
    s_fan_dev.watchdog_sec = cfg->default_watchdog_s;
    s_fan_dev.failsafe_duty_pct = cfg->failsafe_duty_pct;
    s_fan_dev.ops = cfg->ops;
    s_fan_dev.priv = cfg->priv;

    /* Preserve firmware-configured PWM state on takeover (no sudden jump). */
    uint32_t init_raw = fan_duty_to_raw(cfg->failsafe_duty_pct,
                                        cfg->pwm_max, cfg->default_inverted);
    bool enabled = true;
    if (cfg->ops->get_raw &&
        cfg->ops->get_raw(&s_fan_dev, &init_raw, &enabled) == 0) {
        if (init_raw > cfg->pwm_max)
            init_raw = cfg->pwm_max;
    }
    s_fan_dev.pwm_raw = init_raw;
    s_fan_dev.duty_pct = fan_raw_to_duty(init_raw, cfg->pwm_max,
                                         cfg->default_inverted);

    init_timer(&s_fan_dev.wd_timer, fan_watchdog_cb, &s_fan_dev, 0);
    s_fan_dev.registered = true;

    if (out_dev)
        *out_dev = &s_fan_dev;

    log_info("[fan] registered %s (duty=%u%% raw=%u/%u inv=%u freq=%uHz wd=%us)\n",
             s_fan_dev.driver_name,
             (unsigned)s_fan_dev.duty_pct,
             (unsigned)s_fan_dev.pwm_raw,
             (unsigned)s_fan_dev.pwm_max,
             s_fan_dev.inverted ? 1u : 0u,
             (unsigned)s_fan_dev.freq_hz,
             (unsigned)s_fan_dev.watchdog_sec);

#ifndef OS01_HOST_TEST
    (void)devfs_register_publisher("fan", fan_devfs_publish);
#endif
    return 0;
}

void fan_devfs_register_all(void)
{
    if (!s_fan_dev.registered || s_fan_dev.devfs_published)
        return;

    int rc = devfs_register_chrdev("fan0", &s_fan_dev, &s_fan_devfs_ops);
    if (rc == 0 || rc == -EEXIST) {
        s_fan_dev.devfs_published = true;
    } else {
        log_warn("[fan] failed to publish /dev/fan0 (%d)\n", rc);
    }
}

void fan_shutdown(struct fan_device *dev)
{
    if (!dev)
        return;

    uint64_t flags = spin_lock_irqsave(&dev->lock);
    if (!dev->registered) {
        spin_unlock_irqrestore(&dev->lock, flags);
        return;
    }
    dev->retired = true;
    dev->wd_armed = false;
    uint32_t fs_raw = fan_duty_to_raw(dev->failsafe_duty_pct,
                                      dev->pwm_max, dev->inverted);
    if (dev->ops && dev->ops->set_raw) {
        (void)dev->ops->set_raw(dev, fs_raw);
    }
    dev->pwm_raw = fs_raw;
    dev->duty_pct = dev->failsafe_duty_pct;
    spin_unlock_irqrestore(&dev->lock, flags);

    del_timer(&dev->wd_timer);
}

#ifdef OS01_HOST_TEST
void fan_test_reset(void)
{
    memset(&s_fan_dev, 0, sizeof(s_fan_dev));
}

void fan_test_run_watchdog(struct fan_device *dev)
{
    fan_watchdog_cb(dev);
}

int fan_test_devfs_read(struct fan_device *dev, uint64_t offset,
                        uint64_t size, void *buf)
{
    return fan_read_impl(dev, offset, size, buf);
}

int fan_test_devfs_write(struct fan_device *dev, const void *buf, uint64_t size)
{
    return fan_write_impl(dev, size, buf);
}
#endif

#ifndef _DRIVER_FAN_H
#define _DRIVER_FAN_H

#include <stdbool.h>
#include <stdint.h>

struct fan_device;

struct fan_ops {
    /* Write raw PWM step [0, pwm_max] to hardware and latch/sync.
     * May be called from process context or timer softirq context while
     * holding dev->lock with IRQs disabled; must not sleep or call log_*. */
    int (*set_raw)(struct fan_device *dev, uint32_t raw);
    /* Read back current raw PWM step and output enable state (optional). */
    int (*get_raw)(struct fan_device *dev, uint32_t *out_raw, bool *out_enabled);
};

struct fan_config {
    const char *driver_name;     /* e.g. "q8b-lpg3" */
    uint32_t pwm_max;            /* e.g. 63 (6-bit) */
    uint32_t freq_hz;            /* e.g. 25000 */
    bool default_inverted;       /* Q8B default true (Q20 inverting MOSFET) */
    uint32_t default_watchdog_s; /* default 30 (0 disables watchdog) */
    uint32_t failsafe_duty_pct;  /* watchdog / shutdown duty %, default 100 */
    const struct fan_ops *ops;
    void *priv;
};

void *fan_get_priv(const struct fan_device *dev);

uint32_t fan_duty_to_raw(uint32_t duty_pct, uint32_t pwm_max, bool inverted);
uint32_t fan_raw_to_duty(uint32_t raw, uint32_t pwm_max, bool inverted);

int fan_register(const struct fan_config *cfg, struct fan_device **out_dev);
void fan_devfs_register_all(void);
void fan_shutdown(struct fan_device *dev);

#ifdef OS01_HOST_TEST
struct vfs_node;
void fan_test_reset(void);
void fan_test_run_watchdog(struct fan_device *dev);
int fan_test_devfs_read(struct fan_device *dev, uint64_t offset, uint64_t size, void *buf);
int fan_test_devfs_write(struct fan_device *dev, const void *buf, uint64_t size);
#endif

#endif /* _DRIVER_FAN_H */

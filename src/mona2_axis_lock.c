#define DT_DRV_COMPAT zmk_input_processor_mona2_axis_lock

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <drivers/input_processor.h>

#include <stdlib.h>
#include "mona2_live_tuning.h"

LOG_MODULE_DECLARE(mona2_live_trackball, CONFIG_ZMK_LOG_LEVEL);

enum mona2_locked_axis {
    MONA2_AXIS_NONE = 0,
    MONA2_AXIS_X = 1,
    MONA2_AXIS_Y = 2,
};

struct mona2_axis_lock_config {
    int32_t lock_threshold;
    int64_t idle_reset_ms;
};

struct mona2_axis_lock_data {
    enum mona2_locked_axis locked;
    int32_t accum_x;
    int32_t accum_y;
    int32_t frame_x;
    int32_t frame_y;
    int32_t cross_accum;
    int64_t last_motion_ms;
    bool has_motion;
};

static int mona2_axis_lock_handle_event(const struct device *dev, struct input_event *event,
                                        uint32_t param1, uint32_t param2,
                                        struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);

    if (event->type != INPUT_EV_REL ||
        (event->code != INPUT_REL_X && event->code != INPUT_REL_Y)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    const struct mona2_axis_lock_config *cfg = dev->config;
    struct mona2_axis_lock_data *data = dev->data;

    unsigned int key = irq_lock();

    if (event->code == INPUT_REL_X) {
        data->frame_x += event->value;
    } else {
        data->frame_y += event->value;
    }

    if (!event->sync) {
        event->value = 0;
        irq_unlock(key);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    int32_t fx = data->frame_x;
    int32_t fy = data->frame_y;
    data->frame_x = 0;
    data->frame_y = 0;

    if (fx == 0 && fy == 0) {
        event->value = 0;
        irq_unlock(key);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    int64_t now = k_uptime_get();
    if (data->has_motion && (now - data->last_motion_ms >= cfg->idle_reset_ms)) {
        data->locked = MONA2_AXIS_NONE;
        data->accum_x = 0;
        data->accum_y = 0;
        data->cross_accum = 0;
    }
    data->last_motion_ms = now;
    data->has_motion = true;

    int32_t switch_thresh = (int32_t)mona2_get_media_switch_threshold();
    if (switch_thresh <= 0) {
        switch_thresh = 14;
    }

    if (data->locked == MONA2_AXIS_NONE) {
        data->accum_x += fx;
        data->accum_y += fy;
        int32_t ax = abs(data->accum_x);
        int32_t ay = abs(data->accum_y);

        if ((ax + ay) < cfg->lock_threshold) {
            event->value = 0;
        } else if (ay >= ax) {
            data->locked = MONA2_AXIS_Y;
            event->code = INPUT_REL_Y;
            event->value = data->accum_y;
            data->accum_x = 0;
            data->accum_y = 0;
            data->cross_accum = 0;
        } else {
            data->locked = MONA2_AXIS_X;
            event->code = INPUT_REL_X;
            event->value = data->accum_x;
            data->accum_x = 0;
            data->accum_y = 0;
            data->cross_accum = 0;
        }
    } else if (data->locked == MONA2_AXIS_Y) {
        if (abs(fx) * 2 > abs(fy) * 3) {
            data->cross_accum += fx;
            if (abs(data->cross_accum) >= switch_thresh) {
                data->locked = MONA2_AXIS_X;
                event->code = INPUT_REL_X;
                event->value = data->cross_accum;
                data->cross_accum = 0;
            } else {
                event->value = 0;
            }
        } else {
            if (abs(fy) >= abs(fx)) {
                data->cross_accum = 0;
            }
            event->code = INPUT_REL_Y;
            event->value = fy;
        }
    } else {
        if (abs(fy) * 2 > abs(fx) * 3) {
            data->cross_accum += fy;
            if (abs(data->cross_accum) >= switch_thresh) {
                data->locked = MONA2_AXIS_Y;
                event->code = INPUT_REL_Y;
                event->value = data->cross_accum;
                data->cross_accum = 0;
            } else {
                event->value = 0;
            }
        } else {
            if (abs(fx) >= abs(fy)) {
                data->cross_accum = 0;
            }
            event->code = INPUT_REL_X;
            event->value = fx;
        }
    }

    irq_unlock(key);
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api mona2_axis_lock_api = {
    .handle_event = mona2_axis_lock_handle_event,
};

#define MONA2_AXIS_LOCK_INST(n)                                                                     \
    static struct mona2_axis_lock_data mona2_axis_lock_data_##n;                                    \
    static const struct mona2_axis_lock_config mona2_axis_lock_cfg_##n = {                          \
        .lock_threshold = DT_INST_PROP_OR(n, lock_threshold, 6),                                    \
        .idle_reset_ms = DT_INST_PROP_OR(n, idle_reset_ms, 220),                                    \
    };                                                                                              \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, &mona2_axis_lock_data_##n, &mona2_axis_lock_cfg_##n,     \
                          POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &mona2_axis_lock_api);

DT_INST_FOREACH_STATUS_OKAY(MONA2_AXIS_LOCK_INST)

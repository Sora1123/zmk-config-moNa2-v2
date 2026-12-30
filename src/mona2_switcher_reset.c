#define DT_DRV_COMPAT zmk_input_processor_mona2_switcher_reset

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <drivers/input_processor.h>
#include <zmk/behavior.h>
#include <zmk/behavior_queue.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/keymap.h>

#include <limits.h>
#include <stdlib.h>
#include "mona2_live_tuning.h"

LOG_MODULE_DECLARE(mona2_live_trackball, CONFIG_ZMK_LOG_LEVEL);

enum mona2_sw_dir {
    MONA2_SW_DIR_NONE = 0,
    MONA2_SW_DIR_RIGHT = 1,
    MONA2_SW_DIR_LEFT = 2,
    MONA2_SW_DIR_UP = 3,
    MONA2_SW_DIR_DOWN = 4,
};

struct mona2_switcher_reset_config {
    uint8_t base_layer;
    uint8_t win_base_layer;
    uint8_t win_mode_layer;
    uint8_t cmd_layer;
    uint8_t ctrl_layer;
    int32_t switch_threshold;
};

struct mona2_switcher_reset_data {
    struct k_work end_work;
    struct k_work_delayable start_work;
    const struct device *dev;
    int32_t frame_x;
    int32_t frame_y;
    int32_t cross_accum;
    int64_t guard_until_ms;
    uint8_t pending_dir;
};

static void mona2_invoke_node(const char *dev_name) {
    struct zmk_behavior_binding binding = {
        .behavior_dev = dev_name,
        .param1 = 0,
        .param2 = 0,
    };
    struct zmk_behavior_binding_event event = {
        .position = INT32_MAX,
        .timestamp = k_uptime_get(),
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL,
#endif
    };
    zmk_behavior_queue_add(&event, binding, true, 0);
    zmk_behavior_queue_add(&event, binding, false, 0);
}

static void mona2_end_work_handler(struct k_work *work) {
    struct mona2_switcher_reset_data *data =
        CONTAINER_OF(work, struct mona2_switcher_reset_data, end_work);
    const struct mona2_switcher_reset_config *cfg = data->dev->config;

#if DT_NODE_EXISTS(DT_NODELABEL(end_switcher))
    mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(end_switcher)));
#else
    if (zmk_keymap_layer_active(cfg->cmd_layer)) {
        zmk_keymap_layer_deactivate(cfg->cmd_layer);
    }
    if (zmk_keymap_layer_active(cfg->ctrl_layer)) {
        zmk_keymap_layer_deactivate(cfg->ctrl_layer);
    }
#endif
    ARG_UNUSED(cfg);
    k_work_reschedule(&data->start_work, K_MSEC(70));
}

static void mona2_start_work_handler(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mona2_switcher_reset_data *data =
        CONTAINER_OF(dwork, struct mona2_switcher_reset_data, start_work);
    const struct mona2_switcher_reset_config *cfg = data->dev->config;

    unsigned int key = irq_lock();
    uint8_t dir = data->pending_dir;
    data->pending_dir = MONA2_SW_DIR_NONE;
    irq_unlock(key);

    if (dir == MONA2_SW_DIR_NONE) {
        return;
    }

    bool base_active = zmk_keymap_layer_active(cfg->base_layer) ||
                       zmk_keymap_layer_active(cfg->win_base_layer);
    if (!base_active) {
        return;
    }

    bool win_mode = zmk_keymap_layer_active(cfg->win_mode_layer);

    switch (dir) {
    case MONA2_SW_DIR_UP:
#if DT_NODE_EXISTS(DT_NODELABEL(start_ctrl_tab_prev))
        mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_ctrl_tab_prev)));
#endif
        break;
    case MONA2_SW_DIR_DOWN:
#if DT_NODE_EXISTS(DT_NODELABEL(start_ctrl_tab_next))
        mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_ctrl_tab_next)));
#endif
        break;
    case MONA2_SW_DIR_RIGHT:
        if (win_mode) {
#if DT_NODE_EXISTS(DT_NODELABEL(start_alt_tab_next))
            mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_alt_tab_next)));
#endif
        } else {
#if DT_NODE_EXISTS(DT_NODELABEL(start_cmd_tab_next))
            mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_cmd_tab_next)));
#endif
        }
        break;
    case MONA2_SW_DIR_LEFT:
        if (win_mode) {
#if DT_NODE_EXISTS(DT_NODELABEL(start_alt_tab_prev))
            mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_alt_tab_prev)));
#endif
        } else {
#if DT_NODE_EXISTS(DT_NODELABEL(start_cmd_tab_prev))
            mona2_invoke_node(DEVICE_DT_NAME(DT_NODELABEL(start_cmd_tab_prev)));
#endif
        }
        break;
    default:
        break;
    }
}

static int mona2_switcher_reset_handle_event(const struct device *dev, struct input_event *event,
                                             uint32_t param1, uint32_t param2,
                                             struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);

    if (event->type != INPUT_EV_REL ||
        (event->code != INPUT_REL_X && event->code != INPUT_REL_Y)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    const struct mona2_switcher_reset_config *cfg = dev->config;
    struct mona2_switcher_reset_data *data = dev->data;

    bool cmd_active = zmk_keymap_layer_active(cfg->cmd_layer);
    bool ctrl_active = zmk_keymap_layer_active(cfg->ctrl_layer);
    bool submit_switch = false;

    unsigned int key = irq_lock();
    int64_t now = k_uptime_get();

    if (now < data->guard_until_ms) {
        data->frame_x = 0;
        data->frame_y = 0;
        data->cross_accum = 0;
        event->value = 0;
        irq_unlock(key);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (!cmd_active && !ctrl_active) {
        data->frame_x = 0;
        data->frame_y = 0;
        data->cross_accum = 0;
        irq_unlock(key);
        return ZMK_INPUT_PROC_CONTINUE;
    }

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

    int32_t sw_thresh = (int32_t)mona2_get_switcher_switch_threshold();
    if (sw_thresh <= 0) {
        sw_thresh = cfg->switch_threshold;
    }

    if (cmd_active) {
        if (abs(fy) * 2 > abs(fx) * 3) {
            data->cross_accum += fy;
            event->value = 0;
            if (abs(data->cross_accum) >= sw_thresh) {
                data->pending_dir = (data->cross_accum < 0) ? MONA2_SW_DIR_UP : MONA2_SW_DIR_DOWN;
                data->cross_accum = 0;
                data->guard_until_ms = now + 280;
                submit_switch = true;
            }
        } else {
            if (abs(fx) >= abs(fy)) {
                data->cross_accum = 0;
            }
            event->code = INPUT_REL_X;
            event->value = fx;
        }
    } else {
        if (abs(fx) * 2 > abs(fy) * 3) {
            data->cross_accum += fx;
            event->value = 0;
            if (abs(data->cross_accum) >= sw_thresh) {
                data->pending_dir = (data->cross_accum > 0) ? MONA2_SW_DIR_RIGHT : MONA2_SW_DIR_LEFT;
                data->cross_accum = 0;
                data->guard_until_ms = now + 280;
                submit_switch = true;
            }
        } else {
            if (abs(fy) >= abs(fx)) {
                data->cross_accum = 0;
            }
            event->code = INPUT_REL_Y;
            event->value = fy;
        }
    }

    irq_unlock(key);

    if (submit_switch) {
        k_work_submit(&data->end_work);
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static int mona2_switcher_reset_init(const struct device *dev) {
    struct mona2_switcher_reset_data *data = dev->data;
    data->dev = dev;
    k_work_init(&data->end_work, mona2_end_work_handler);
    k_work_init_delayable(&data->start_work, mona2_start_work_handler);
    return 0;
}

static const struct zmk_input_processor_driver_api mona2_switcher_reset_api = {
    .handle_event = mona2_switcher_reset_handle_event,
};

#define MONA2_SWITCHER_RESET_INST(n)                                                                \
    static struct mona2_switcher_reset_data mona2_switcher_reset_data_##n;                          \
    static const struct mona2_switcher_reset_config mona2_switcher_reset_cfg_##n = {                \
        .base_layer = DT_INST_PROP_OR(n, base_layer, 24),                                           \
        .win_base_layer = DT_INST_PROP_OR(n, win_base_layer, 27),                                   \
        .win_mode_layer = DT_INST_PROP_OR(n, win_mode_layer, 10),                                   \
        .cmd_layer = DT_INST_PROP_OR(n, cmd_layer, 25),                                             \
        .ctrl_layer = DT_INST_PROP_OR(n, ctrl_layer, 26),                                           \
        .switch_threshold = DT_INST_PROP_OR(n, switch_threshold, 18),                               \
    };                                                                                              \
    DEVICE_DT_INST_DEFINE(n, mona2_switcher_reset_init, NULL, &mona2_switcher_reset_data_##n,      \
                          &mona2_switcher_reset_cfg_##n, POST_KERNEL,                               \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &mona2_switcher_reset_api);

DT_INST_FOREACH_STATUS_OKAY(MONA2_SWITCHER_RESET_INST)

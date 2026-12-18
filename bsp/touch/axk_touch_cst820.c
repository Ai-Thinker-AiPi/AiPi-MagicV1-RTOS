/**
 * @file    axk_touch_cst820.c
 * @brief   Hynitron CST820 自电容触摸（I2C1）复位、探测与读取（免主机校准）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-10
 *
 * 免校准依据（CST820 数据手册 V1.2）：
 *   - 芯片内置自电容检测与 DSP，手册明确「模组参数自动调校」，未提供主机侧坐标校准寄存器/算法；
 *   - 带机确认原始坐标范围 0..460，与 460x460 面板分辨率一一对应，可直接作为屏幕坐标；
 *   - 因此不再启用主机端四点/五点校准或仿射拟合，仅保留显示旋转逆变换 axk_lcd_rot_touch()。
 *   - 手册只公开 I2C 读写时序与示例（0x1F/0x1E/0x21 等），未附完整寄存器表；上报解析沿用
 *     CST816S/CST820 通用布局（0x01 起连续 6 字节：手势、触点数、XH、XL、YH、YL）。
 */
#include <string.h>

#include "bflb_core.h"
#include "bflb_gpio.h"
#include "bflb_i2c.h"

#include "lvgl.h"

#include "axk/common/axk_log.h"
#include "axk_i2c1_bus.h"
#include "bflb_mtimer.h"

#include "axk_touch_cst820.h"
#include "axk_lcd_co5300.h"
#include "axk_lcd_lvgl.h"
#include "axk_lcd_rotate.h"
#include "axk_backlight.h"

/** @brief touch 日志开关：0=关掉（代码保留，改 1 恢复） */
#define AXK_TOUCH_LOG_ENABLE 1
#if AXK_TOUCH_LOG_ENABLE
#define AXK_TOUCH_LOG(...) AXK_LOGI(__VA_ARGS__)
#else
#define AXK_TOUCH_LOG(...) ((void)0)
#endif


/** @brief 是否启用候选上报映射（1=按候选布局解析坐标，0=仅读原始字节） */
#define AXK_TOUCH_CST820_USE_CANDIDATE_MAP 1

/** @brief 候选映射下的寄存器起点（待厂商文档确认） */
/* CST816S/CST820 通用寄存器布局（读 0x01 起 6 字节）：
 *   [0]=手势  [1]=触点数  [2]=X 高 4 bit  [3]=X 低 8 bit  [4]=Y 高 4 bit  [5]=Y 低 8 bit */
#define AXK_TOUCH_CST820_REG_GESTURE       0x01U
#define AXK_TOUCH_CST820_REG_STATUS        0x02U
#define AXK_TOUCH_CST820_REG_POINT1        0x03U

/** @brief 复位与上电等待时间（手册：Tpor 100 ms、复位脉冲 >= 0.1 ms、复位后 100 ms） */
#define AXK_TOUCH_POWER_ON_MS              100U
#define AXK_TOUCH_RST_LOW_MS               10U
#define AXK_TOUCH_RST_WAIT_MS              200U

static struct bflb_device_s *s_axk_touch_i2c;
static struct bflb_device_s *s_axk_touch_gpio;

/** @brief 轮询兜底间隔（ms）：INT 不触发时仍能感知触摸 */
#define AXK_TOUCH_FALLBACK_MS 50U

/** @brief 触摸 INT 触发标志：ISR 置位，LVGL 读回调消费 */
static volatile bool s_axk_touch_irq;
/** @brief 上一次上报是否为按下（按下期间需要持续读，才能抓到抬起） */
static volatile bool s_axk_touch_pressed;
/** @brief 最近一次按下的时间戳（ms），用于空闲自动调光 */
static volatile uint32_t s_axk_touch_last_ms;
/** @brief 熄屏唤醒的那一下：从按下到抬手整段吞掉，不交给 LVGL（避免点亮瞬间误点控件） */
static bool s_axk_touch_wake_swallow;

/** @brief 点击判定：按下到抬起达到该时长视为长按（与 LVGL 默认 long_press_time=400ms 一致） */
#define AXK_TOUCH_TAP_MAX_MS 400U
/** @brief 点击判定：按下到抬起期间最大位移超过该值（px）视为划动 */
#define AXK_TOUCH_TAP_MAX_MOVE 10U

/** @brief 当前是否在跟踪一次按下（候选点击） */
static bool s_axk_touch_gesture_active;
/** @brief 本次按下起点（逻辑坐标）与开始时刻 */
static uint32_t s_axk_touch_gesture_start_ms;
static int32_t s_axk_touch_gesture_start_x;
static int32_t s_axk_touch_gesture_start_y;
/** @brief 本次按下过程中的最大位移平方（px²） */
static uint32_t s_axk_touch_gesture_max_d2;
/** @brief 最近一次抬手的点击判定结果（供 UI 的 CLICKED 回调过滤） */
static volatile bool s_axk_touch_last_tap;

/** @brief 调试用模拟触摸状态 */
static volatile bool s_axk_touch_sim_down;
static int32_t s_axk_touch_sim_x = 230;
static int32_t s_axk_touch_sim_y = 230;

/**
 * @brief 触摸 INT 中断回调（IO43 下降沿）
 *
 * @param[in] pin 触发引脚
 * @return void
 */
static void axk_touch_int_cb(uint8_t pin)
{
    (void)pin;
    s_axk_touch_irq = true;
}

/**
 * @brief 把触摸复位脚驱到指定电平
 *
 * @param[in] high true 高，false 低
 * @return void
 * @note 与 LCD 侧一致：每次写前重新 gpio_init（OUTPUT|INPUT|PULLUP）再 set/reset，
 *       否则对 GPIO>=32 的脚写高不生效（实测 IO43 会读回 0，触摸 IC 一直处于复位）。
 */
static void axk_touch_pin_write(bool high)
{
    if (s_axk_touch_gpio == NULL) {
        return;
    }

    bflb_gpio_init(s_axk_touch_gpio, AXK_TOUCH_PIN_RST,
                   GPIO_OUTPUT | GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);

    if (high) {
        bflb_gpio_set(s_axk_touch_gpio, AXK_TOUCH_PIN_RST);
    } else {
        bflb_gpio_reset(s_axk_touch_gpio, AXK_TOUCH_PIN_RST);
    }
}

int32_t axk_touch_read_raw(uint8_t reg, uint8_t *buf, uint8_t len)
{
    struct bflb_i2c_msg_s msg[2];

    if ((s_axk_touch_i2c == NULL) || (buf == NULL) || (len == 0U) || (len > 16U)) {
        return -1;
    }

    msg[0].addr = AXK_TOUCH_CST820_ADDR;
    msg[0].flags = I2C_M_WRITE;
    msg[0].buffer = &reg;
    msg[0].length = 1;

    msg[1].addr = AXK_TOUCH_CST820_ADDR;
    msg[1].flags = I2C_M_READ;
    msg[1].buffer = buf;
    msg[1].length = len;

    if (axk_i2c1_bus_lock(AXK_I2C1_PRIO_TOUCH) != 0) {
        return -1;
    }

    {
        int ret = (bflb_i2c_transfer(s_axk_touch_i2c, msg, 2) == 0) ? 0 : -1;

        axk_i2c1_bus_unlock();
        return ret;
    }
}

/**
 * @brief 扫描 I2C1 总线（0x08..0x77），日志打印有应答的地址
 *
 * @return void
 * @note 仅用于 bring-up 定位：CST820 应在 0x15。
 */
void axk_touch_scan_bus(void)
{
    struct bflb_i2c_msg_s msg;
    uint8_t dummy = 0U;
    uint8_t found = 0U;

    if (s_axk_touch_i2c == NULL) {
        s_axk_touch_i2c = bflb_device_get_by_name("i2c1");
        if (s_axk_touch_i2c == NULL) {
            AXK_LOGE("[touch] i2c1 not available");
            return;
        }
    }

    for (uint8_t addr = 0x08U; addr < 0x78U; addr++) {
        msg.addr = addr;
        msg.flags = I2C_M_READ;
        msg.buffer = &dummy;
        msg.length = 1U;
        if (bflb_i2c_transfer(s_axk_touch_i2c, &msg, 1) == 0) {
            AXK_TOUCH_LOG("[touch] i2c1 found 0x%02x", (unsigned)addr);
            found++;
        }
    }

    AXK_TOUCH_LOG("[touch] i2c1 scan done, %u device(s)", (unsigned)found);

    /* 再扫一遍 i2c0（排除触摸挂在另一条总线） */
    {
        struct bflb_device_s *i2c0 = bflb_device_get_by_name("i2c0");
        uint8_t n0 = 0U;

        if (i2c0 != NULL) {
            for (uint8_t addr = 0x08U; addr < 0x78U; addr++) {
                msg.addr = addr;
                msg.flags = I2C_M_READ;
                msg.buffer = &dummy;
                msg.length = 1U;
                if (bflb_i2c_transfer(i2c0, &msg, 1) == 0) {
                    AXK_TOUCH_LOG("[touch] i2c0 found 0x%02x", (unsigned)addr);
                    n0++;
                }
            }
            AXK_TOUCH_LOG("[touch] i2c0 scan done, %u device(s)", (unsigned)n0);
        }
    }
}

int32_t axk_touch_init(void)
{
    uint8_t probe = 0U;

    s_axk_touch_i2c = bflb_device_get_by_name("i2c1");
    if (s_axk_touch_i2c == NULL) {
        return -1;
    }

    s_axk_touch_gpio = bflb_device_get_by_name("gpio");
    if (s_axk_touch_gpio != NULL) {
        bflb_gpio_init(s_axk_touch_gpio, AXK_TOUCH_PIN_RST, GPIO_OUTPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
        bflb_gpio_init(s_axk_touch_gpio, AXK_TOUCH_PIN_INT, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN | GPIO_DRV_1);
        /* INT 下降沿触发：有触摸才读 I2C，没触摸时完全不占用总线/CPU */
        bflb_gpio_int_init(s_axk_touch_gpio, AXK_TOUCH_PIN_INT, GPIO_INT_TRIG_MODE_SYNC_FALLING_EDGE);
        bflb_gpio_irq_attach(AXK_TOUCH_PIN_INT, axk_touch_int_cb);
        bflb_gpio_int_clear(s_axk_touch_gpio, AXK_TOUCH_PIN_INT);
        bflb_gpio_int_mask(s_axk_touch_gpio, AXK_TOUCH_PIN_INT, false);

        bflb_mtimer_delay_ms(AXK_TOUCH_POWER_ON_MS);
        axk_touch_pin_write(false);
        bflb_mtimer_delay_ms(AXK_TOUCH_RST_LOW_MS);
        axk_touch_pin_write(true);
        bflb_mtimer_delay_ms(AXK_TOUCH_RST_WAIT_MS);
        AXK_TOUCH_LOG("[touch] TP_RST(IO%u) -> %d", (unsigned)AXK_TOUCH_PIN_RST,
                 (int)bflb_gpio_read(s_axk_touch_gpio, AXK_TOUCH_PIN_RST));
    }

    if (axk_touch_read_raw(0x00U, &probe, 1U) != 0) {
        AXK_LOGW("[touch] no ack at 0x%02x (rst 10ms/200ms), scanning bus", (unsigned)AXK_TOUCH_CST820_ADDR);
        axk_touch_scan_bus();
        /* 诊断：0x19 若是 SC7A20，读 WHO_AM_I(0x0F)=0x11；同时看 TP_INT 电平 */
        {
            struct bflb_i2c_msg_s m[2];
            uint8_t reg = 0x0FU;
            uint8_t id = 0U;

            m[0].addr = 0x19U; m[0].flags = I2C_M_WRITE; m[0].buffer = &reg; m[0].length = 1U;
            m[1].addr = 0x19U; m[1].flags = I2C_M_READ;  m[1].buffer = &id;  m[1].length = 1U;
            if (bflb_i2c_transfer(s_axk_touch_i2c, m, 2) == 0) {
                AXK_TOUCH_LOG("[touch] dev 0x19 WHO_AM_I=0x%02x %s", (unsigned)id,
                         (id == 0x11U) ? "(SC7A20 加速度计)" : "(未知)");
            }
            if (s_axk_touch_gpio != NULL) {
                AXK_TOUCH_LOG("[touch] TP_INT(IO%u)=%d  TP_RST(IO%u)=%d", (unsigned)AXK_TOUCH_PIN_INT,
                         (int)bflb_gpio_read(s_axk_touch_gpio, AXK_TOUCH_PIN_INT), (unsigned)AXK_TOUCH_PIN_RST,
                         (int)bflb_gpio_read(s_axk_touch_gpio, AXK_TOUCH_PIN_RST));
            }
        }
        return -2;
    }

    AXK_TOUCH_LOG("[touch] cst820 ack, reg0=0x%02x", (unsigned)probe);

    return 0;
}

int32_t axk_touch_read(axk_touch_point_t *point)
{
    uint8_t raw[6] = { 0U };
    uint8_t status = 0U;

    if (point == NULL) {
        return -1;
    }

    point->points = 0U;
    point->x = 0U;
    point->y = 0U;

    /* 从 0x01 起连续读 6 字节：手势 + 触点数 + X/Y */
    if (axk_touch_read_raw(AXK_TOUCH_CST820_REG_GESTURE, raw, sizeof(raw)) != 0) {
        return -1;
    }

    status = raw[1]; /* raw[0] 是手势，raw[1] 才是触点数 */

#if (AXK_TOUCH_CST820_USE_CANDIDATE_MAP == 1)
    /* 0x01 起：raw[1]=触点数，raw[2]=Xh(低4位有效)，raw[3]=Xl，raw[4]=Yh，raw[5]=Yl */
    point->points = (uint8_t)(status & 0x0FU);
    /* CST820 最多 2 点；>5 视为噪声（轮询兜底时读到脏数据会误判"有触摸"，
     * 导致空闲计时一直被重置、自动调光永不触发） */
    if (point->points > 5U) {
        point->points = 0U;
    }
    if (point->points != 0U) {
        point->x = (uint16_t)(((uint16_t)(raw[2] & 0x0FU) << 8) | (uint16_t)raw[3]);
        point->y = (uint16_t)(((uint16_t)(raw[4] & 0x0FU) << 8) | (uint16_t)raw[5]);
        /* 坐标超出面板（460x460）说明是脏数据，按"无触摸"处理 */
        if ((point->x >= 460U) || (point->y >= 460U)) {
            point->points = 0U;
            point->x = 0U;
            point->y = 0U;
        }
    }
#else
    /* 映射未确认前只暴露原始字节：status 先当作触点数占位，坐标保持 0 */
    point->points = (status != 0U) ? 1U : 0U;
#endif

    return 0;
}

/**
 * @brief LVGL 输入设备读取回调（在 LVGL 任务里被调用）
 *
 * @param[in]  indev LVGL 输入设备
 * @param[out] data  上报数据
 * @return void
 * @note LV_OS_NONE 下 LVGL 无内部锁，本回调只在渲染任务上下文执行。
 */
static void axk_touch_indev_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static uint32_t s_last_log_ms;
    static uint32_t s_last_poll_ms;
    axk_touch_point_t p;
    uint32_t now = bflb_mtimer_get_time_ms();
    bool sim_down = s_axk_touch_sim_down;

    (void)indev;

    /* 读取条件：INT 触发 / 正在按住 / 轮询兜底到期。
     * 兜底必须有：一旦 TP_INT 没接或没触发，纯 INT 方案会让触摸彻底失效
     * （实测就是这样：自动变暗后触摸无反应，屏幕亮度也回不来）。 */
    if (!sim_down && !s_axk_touch_irq && !s_axk_touch_pressed &&
        ((now - s_last_poll_ms) < AXK_TOUCH_FALLBACK_MS)) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    s_last_poll_ms = now;
    s_axk_touch_irq = false;

    if (sim_down) {
        p.points = 1U;
        p.x = (uint16_t)s_axk_touch_sim_x;
        p.y = (uint16_t)s_axk_touch_sim_y;
    }

    if (sim_down || ((axk_touch_read(&p) == 0) && (p.points > 0U))) {
        s_axk_touch_pressed = true;
        s_axk_touch_last_ms = bflb_mtimer_get_time_ms();

        /* 熄屏（OFF/SLEEP，或正在渐暗到熄屏）与暗屏（DIM，或正向 DIM 渐暗）时的触摸：
         * 都只负责唤醒屏幕（回全亮）。这一按从按下到抬手都不上报 PRESSED（只回 RELEASED），
         * 否则亮屏之后同一按的坐标会被 LVGL 当成一次点击，误触控件。抬手后的下一次触摸才正常。 */
        if (s_axk_touch_wake_swallow || axk_backlight_is_off() || axk_backlight_is_dim()) {
            if (!s_axk_touch_wake_swallow) {
                s_axk_touch_wake_swallow = true;
                axk_backlight_wake();
                AXK_TOUCH_LOG("[touch] screen off/dim: wake only (swallow gesture)");
            }
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
        {
            uint32_t tx = (uint32_t)p.x;
            uint32_t ty = (uint32_t)p.y;

            /* 显示按陀螺仪旋转后，触摸原始坐标要逆变换回未旋转的逻辑坐标 */
            axk_lcd_rot_touch(AXK_LCD_WIDTH, AXK_LCD_HEIGHT, axk_lcd_lvgl_get_rotation(), &tx, &ty);
            data->point.x = (int32_t)tx;
            data->point.y = (int32_t)ty;
        }

        /* 点击资格追踪：记录起点/最长位移/时长；抬手时据此判断是短按点击还是长按/划动 */
        if (!s_axk_touch_gesture_active) {
            s_axk_touch_gesture_active = true;
            s_axk_touch_gesture_start_ms = now;
            s_axk_touch_gesture_start_x = data->point.x;
            s_axk_touch_gesture_start_y = data->point.y;
            s_axk_touch_gesture_max_d2 = 0U;
        } else {
            int32_t dx = data->point.x - s_axk_touch_gesture_start_x;
            int32_t dy = data->point.y - s_axk_touch_gesture_start_y;
            uint32_t d2 = (uint32_t)(dx * dx + dy * dy);

            if (d2 > s_axk_touch_gesture_max_d2) {
                s_axk_touch_gesture_max_d2 = d2;
            }
        }
        data->state = LV_INDEV_STATE_PRESSED;

        if ((bflb_mtimer_get_time_ms() - s_last_log_ms) > 100U) {
            s_last_log_ms = bflb_mtimer_get_time_ms();
            AXK_TOUCH_LOG("[touch] raw=(%u,%u) -> (%d,%d) rot=%u points=%u", (unsigned)p.x, (unsigned)p.y, (int)data->point.x, (int)data->point.y, (unsigned)axk_lcd_lvgl_get_rotation(), (unsigned)p.points);
        }
    } else {
        s_axk_touch_pressed = false;
        if (s_axk_touch_wake_swallow) {
            s_axk_touch_wake_swallow = false;
            AXK_TOUCH_LOG("[touch] wake gesture released; next press is normal");
        }
        if (s_axk_touch_gesture_active) {
            uint32_t dur = now - s_axk_touch_gesture_start_ms;
            bool moved = s_axk_touch_gesture_max_d2 >
                         (AXK_TOUCH_TAP_MAX_MOVE * AXK_TOUCH_TAP_MAX_MOVE);

            s_axk_touch_last_tap = (dur < AXK_TOUCH_TAP_MAX_MS) && !moved;
            s_axk_touch_gesture_active = false;
            AXK_TOUCH_LOG("[touch] release: %s (dur=%ums move2=%u)",
                          s_axk_touch_last_tap ? "TAP" : "not-click", (unsigned)dur,
                          (unsigned)s_axk_touch_gesture_max_d2);
        } else {
            s_axk_touch_last_tap = false; /* 熄屏唤醒吞咽的一按 / 非点击抬手 */
        }
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

int32_t axk_touch_lvgl_init(void)
{
    lv_indev_t *indev = lv_indev_create();

    if (indev == NULL) {
        return -1;
    }

    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, axk_touch_indev_cb);

    /* 触摸轮询 20 ms（默认周期更慢），交互优先 */
    {
        lv_timer_t *t = lv_indev_get_read_timer(indev);

        if (t != NULL) {
            lv_timer_set_period(t, 20U);
        }
    }

    AXK_TOUCH_LOG("[touch] lvgl indev registered");
    return 0;
}

uint32_t axk_touch_idle_ms(void)
{
    return bflb_mtimer_get_time_ms() - s_axk_touch_last_ms;
}

/**
 * @brief 标记一次非触摸活动，重置空闲计时（设备插入唤醒屏幕用）
 *
 * @return void
 */
void axk_touch_mark_activity(void)
{
    s_axk_touch_last_ms = bflb_mtimer_get_time_ms();
}

bool axk_touch_last_release_was_tap(void)
{
    return s_axk_touch_last_tap;
}

/**
 * @brief 调试：模拟触摸按下/抬起（无物理触摸时验证点击过滤）
 *
 * @param[in] down true=按下 false=抬起
 * @return void
 */
void axk_touch_debug_sim(bool down)
{
    if (down) {
        s_axk_touch_last_tap = false;
    }
    s_axk_touch_sim_down = down;
}

/**
 * @brief 调试：设置模拟触摸的逻辑坐标
 *
 * @param[in] x 逻辑 x
 * @param[in] y 逻辑 y
 * @return void
 */
void axk_touch_debug_sim_point(uint16_t x, uint16_t y)
{
    s_axk_touch_sim_x = (int32_t)x;
    s_axk_touch_sim_y = (int32_t)y;
}

/**
 * @brief 调试：把空闲计时往前调（快速触发 DIM/OFF）
 *
 * @param[in] idle_ms 要设置的已空闲毫秒数
 * @return void
 */
void axk_touch_debug_set_idle_ms(uint32_t idle_ms)
{
    s_axk_touch_last_ms = bflb_mtimer_get_time_ms() - idle_ms;
}

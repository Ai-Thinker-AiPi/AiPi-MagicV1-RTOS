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
#include "FreeRTOS.h"
#include "task.h"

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
#define AXK_TOUCH_FALLBACK_MS 15U
/** @brief 按住时输入任务采样间隔（ms）：1000Hz 采样，配合 LVGL 即时唤醒把触摸响应压到毫秒级 */
#define AXK_TOUCH_PRESS_POLL_MS 1U

/** @brief 最近一次按下的时间戳（ms），用于空闲自动调光 */
static volatile uint32_t s_axk_touch_last_ms;
/** @brief 输入采样任务与 LVGL 读回调之间的最新快照（无锁 seqlock：seq 每次发布 +1） */
static volatile uint32_t s_axk_touch_seq;
static volatile uint32_t s_axk_touch_pressed;   /* 1=最新样本按下 */
static volatile int32_t s_axk_touch_x;          /* 逻辑坐标（已做旋转逆变换） */
static volatile int32_t s_axk_touch_y;
/** @brief 独立输入采样任务（I2C 只在它里面做）；LVGL 读回调只拷贝快照 */
static TaskHandle_t s_axk_touch_task;
/** @brief LVGL 输入设备（只用于渲染任务上下文把 read timer 置 ready） */
static lv_indev_t *s_axk_touch_indev;
/** @brief 最近一次是否向 LVGL 通知过按压：按下期间每样本通知，抬手时补一次 */
static uint8_t s_axk_touch_notified_down;
/** @brief 1 = 硬件初始化完成（axk_touch_init 成功后才允许采样） */
static volatile uint8_t s_axk_touch_ready;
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

/**
 * @brief 触摸 INT 中断回调（IO43 下降沿）
 *
 * @param[in] pin 触发引脚
 * @return void
 */
static void axk_touch_int_cb(uint8_t pin)
{
    BaseType_t woken = pdFALSE;

    (void)pin;

    /* 中断里只唤醒采样任务（不读 I2C、不碰 LVGL）。任务未建好前丢弃即可，
     * 采样任务本身有 15ms 超时兜底，不会漏掉初始触摸。 */
    if (s_axk_touch_task != NULL) {
        vTaskNotifyGiveFromISR(s_axk_touch_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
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
    s_axk_touch_ready = 1U;   /* 硬件就绪后才允许输入任务采样 */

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
 * @brief 独立触摸采样任务：INT 唤醒或 10~15ms 超时读 CST820，把最新样本发布为快照
 *
 * 之前 `axk_touch_read()` 在 LVGL read_cb 里做：lv_timer_handler() 一旦在重绘/flush 上
 * 花了 40ms，采样就被量化到 40ms 一次。这里挪到独立任务（优先级高于 LVGL 任务），
 * 采样按 10ms 节拍自己走；LVGL 读回调只拷贝内存快照（不做 I2C）。
 * 按着时每 10ms 采一次；松开后 15ms 轮询兜底（INT 不触发时也不会失联）。
 */
static void axk_touch_input_task(void *arg)
{
    uint8_t skip_wait = 0U;

    (void)arg;

    for (;;) {
        axk_touch_point_t p;

        if (skip_wait == 0U) {
            uint32_t to_ms = (s_axk_touch_pressed != 0U) ? 10U : AXK_TOUCH_FALLBACK_MS;

            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(to_ms));
        }
        skip_wait = 0U;
        if (s_axk_touch_ready == 0U) {
            continue;
        }
        bool down = false;
        uint32_t tx = 0U;
        uint32_t ty = 0U;

        if ((axk_touch_read(&p) == 0) && (p.points > 0U)) {
            tx = (uint32_t)p.x;
            ty = (uint32_t)p.y;
            /* 显示按陀螺仪旋转后，触摸原始坐标要逆变换回未旋转的逻辑坐标。
             * I2C 读与旋转都在 seqlock 之外做 —— 以前奇区间把 I2C（mutex 重试最多 30ms）
             * 都圈进去，读侧要空转等写；现在奇区间只有写 3 个字段的几条指令。 */
            axk_lcd_rot_touch(AXK_LCD_WIDTH, AXK_LCD_HEIGHT, axk_lcd_lvgl_get_rotation(), &tx, &ty);
            s_axk_touch_last_ms = bflb_mtimer_get_time_ms();
            down = true;
        }
        /* 标准 seqlock 写序：seq 奇数（写中）→ 屏障 → 写快照 → 屏障 → seq 偶数（写完） */
        s_axk_touch_seq = s_axk_touch_seq + 1U;
        __sync_synchronize();
        if (down) {
            s_axk_touch_x = (int32_t)tx;
            s_axk_touch_y = (int32_t)ty;
            s_axk_touch_pressed = 1U;
        } else {
            s_axk_touch_pressed = 0U;
        }
        __sync_synchronize();
        s_axk_touch_seq = s_axk_touch_seq + 1U;
        if ((down != 0U) || (s_axk_touch_notified_down != 0U)) {
            s_axk_touch_notified_down = (down != 0U) ? 1U : 0U;
            axk_lcd_lvgl_notify_input();    /* 唤醒 LVGL 立即读快照；抬手也补一次 */
        }
        if (s_axk_touch_pressed != 0U) {
            /* 采样节拍上限 100Hz：TP_INT 可能每几 ms 就抖一次通知，不能让它一直
             * 打断 LVGL（高优先级任务）；按住时固定 10ms 采一次，期间累积的重复
             * 通知清掉，到点直接采（skip_wait）不再多等一个 timeout。 */
            vTaskDelay(pdMS_TO_TICKS(AXK_TOUCH_PRESS_POLL_MS));
            (void)ulTaskNotifyTake(pdTRUE, 0U);
            skip_wait = 1U;
        }
    }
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
    static int32_t s_valid_lx, s_valid_ly;
    static uint32_t s_valid_pressed, s_valid_valid;
    uint32_t now = bflb_mtimer_get_time_ms();
    uint32_t s0, pressed;
    int32_t lx, ly;
    bool got = false;
    uint32_t tries;

    (void)indev;

    /* 只读输入任务发布的快照（无锁 seqlock 读法：读两次 seq 一致才算一次合法样本）。
     * 写侧奇区间现在只有几条赋值（I2C/旋转已移出）；这里仍限次重试（4 次），
     * 万一连续撞上写中就复用上一次有效快照 —— 不做无界空转拖慢 LVGL。 */
    for (tries = 0U; tries < 4U; tries++) {
        s0 = s_axk_touch_seq;
        if ((s0 & 1U) != 0U) {
            continue;           /* 写中（奇数）→ 下一轮（限次） */
        }
        __sync_synchronize();
        pressed = s_axk_touch_pressed;
        lx = s_axk_touch_x;
        ly = s_axk_touch_y;
        __sync_synchronize();
        if (s0 == s_axk_touch_seq) {
            got = true;
            break;              /* 两次 seq 一致且为偶数：快照一致 */
        }
    }
    if (got) {
        s_valid_pressed = pressed;
        s_valid_lx = lx;
        s_valid_ly = ly;
        s_valid_valid = 1U;
    } else if (s_valid_valid != 0U) {
        pressed = s_valid_pressed;
        lx = s_valid_lx;
        ly = s_valid_ly;
    } else {
        pressed = 0U;
        lx = 0;
        ly = 0;
    }

    if (pressed != 0U) {
        /* 触摸事件在同一 LVGL 上下文：立刻把显示刷新周期切回1ms，不等100ms背光轮询 */
        axk_backlight_lvgl_touch_kick();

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
        data->point.x = lx;
        data->point.y = ly;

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
            AXK_LOGD("[touch] p=(%d,%d) rot=%u", (int)data->point.x, (int)data->point.y,
                     (unsigned)axk_lcd_lvgl_get_rotation());
        }
    } else {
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

void axk_touch_lvgl_kick(void)
{
    lv_timer_t *t;

    if (s_axk_touch_indev == NULL) {
        return;
    }
    t = lv_indev_get_read_timer(s_axk_touch_indev);
    if (t != NULL) {
        lv_timer_ready(t);    /* 已在 LVGL 渲染任务上下文：把本次触摸 read timer 提前到本轮执行 */
    }
}

int32_t axk_touch_lvgl_init(void)
{
    lv_indev_t *indev = lv_indev_create();

    if (indev == NULL) {
        return -1;
    }
    s_axk_touch_indev = indev;

    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, axk_touch_indev_cb);

    /* 输入任务每个新样本都会通知 LVGL 任务并把 read timer 置 ready；这里把周期降到1s作为兜底，
     * 不再让 10ms 空轮询平白唤醒渲染任务（空闲功耗/显示 busy 的主要来源之一）。 */
    {
        lv_timer_t *t = lv_indev_get_read_timer(indev);

        if (t != NULL) {
            lv_timer_set_period(t, 1000U);
        }
    }

    /* 独立采样任务：优先级高于 LVGL 渲染任务（configMAX_PRIORITIES-1）→ 重绘期间也能按
     * 10ms 节拍读触摸。它只读 I2C、写快照；不碰 LVGL 对象。 */
    if (xTaskCreate(axk_touch_input_task, "touchin", (3U * 1024U) / sizeof(StackType_t), NULL,
                    configMAX_PRIORITIES - 1U, &s_axk_touch_task) != pdPASS) {
        s_axk_touch_task = NULL;
        AXK_LOGE("[touch] input task create failed");
        return -1;
    }

    AXK_TOUCH_LOG("[touch] lvgl indev registered (input task prio=%d)", (int)(configMAX_PRIORITIES - 1U));
    return 0;
}

bool axk_touch_is_active(void)
{
    return (s_axk_touch_pressed != 0U);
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
 * @brief 调试：把空闲计时往前调（快速触发 DIM/OFF）
 *
 * @param[in] idle_ms 要设置的已空闲毫秒数
 * @return void
 */
void axk_touch_debug_set_idle_ms(uint32_t idle_ms)
{
    s_axk_touch_last_ms = bflb_mtimer_get_time_ms() - idle_ms;
}



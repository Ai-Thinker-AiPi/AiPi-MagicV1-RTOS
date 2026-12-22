#ifndef AXK_RTC_H
#define AXK_RTC_H

#include <stdint.h>

/** @brief RTC 时间（十进制字段） */
typedef struct {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    int second;
    int wday;
    int vl;
} axk_rtc_time_t;

/**
 * @brief 初始化并检查 BM8563，必要时用编译时间写入
 *
 * @return int 0 成功；-1 未找到或读写失败
 */
int axk_rtc_probe(void);

/**
 * @brief 读取 BM8563 当前时间
 *
 * @param[out] tm 时间输出，不能为空
 * @return int 0 成功；-1 失败
 */
int axk_rtc_read(axk_rtc_time_t *tm);

/**
 * @brief 写 BM8563 当前时间（本地时间字段；清 VL；写后回读比对）
 *
 * @param[in] tm 要写入的时间（year 2000..2099，字段十进制，wday 0..6）
 * @return int 0 成功且回读一致；-1 参数非法 / I2C 失败 / 回读不一致
 */
int axk_rtc_write(const axk_rtc_time_t *tm);

#endif /* AXK_RTC_H */

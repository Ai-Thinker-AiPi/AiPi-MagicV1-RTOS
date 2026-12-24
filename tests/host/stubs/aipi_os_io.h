/* 主机单测只使用板级毫秒计数，不引入真实板级 IO。 */
#ifndef AXK_HOST_TEST_AIPI_OS_IO_H
#define AXK_HOST_TEST_AIPI_OS_IO_H

#include <stdint.h>

int axk_board_flash_read(uint32_t addr, uint8_t *buf, uint32_t len);
int axk_board_flash_write(uint32_t addr, uint8_t *buf, uint32_t len);
int axk_board_flash_erase(uint32_t addr, uint32_t len);
uint32_t axk_board_time_ms(void);

#endif

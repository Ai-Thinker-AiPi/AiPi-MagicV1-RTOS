/**
 * @file    ddcp_config.h
 * @brief   Power 板工程对 DDCP 库的本地配置（**不改子模块**，靠 include 顺序覆盖）
 * @author  Ai-Thinker AiPi 团队
 * @date    2026-12-11
 *
 * 本文件与 `third_party/ddcp/config/ddcp_config.h` 同名，编译时把本目录放在
 * 库的 config 目录**之前**，即可覆盖库的默认值而保持子模块干净。
 *
 * 选型：插件端使用 **cJSON 后端**（DDCP_USE_CJSON=1），cJSON 复用 SDK 里已有的那份
 *       `os/components/utils/cjson`，不复制进本仓。
 */
#ifndef DDCP_CONFIG_H
#define DDCP_CONFIG_H

/** @brief 1 = 插件端用 cJSON 解析/组装 */
#define DDCP_USE_CJSON              1

/** @brief cJSON 源码目录（相对本文件解析）：指到 SDK 里已有的那份 */
#define DDCP_CJSON_DIR              "../../os/components/utils/cjson"

/** @brief cJSON 头文件引用名（该目录已在 include 路径里） */
#define DDCP_CJSON_INCLUDE          "cJSON.h"

/** @brief 嵌套上限：与设备侧 AXK_DDCP_MAX_DEPTH 保持一致 */
#define DDCP_CJSON_NESTING_LIMIT    6

#endif /* DDCP_CONFIG_H */

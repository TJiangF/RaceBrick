/* dbgcon.h — USB Serial/JTAG 命令台（仅调试 / 台架自测）
 *
 * 生产构建日志是关掉的（CONFIG_LOG_DEFAULT_LEVEL_NONE），所以这里用 printf
 * 直接输出到 USB Serial/JTAG 控制台（不走 UART0，UART0 专供 ML307C）。
 * 命令以 \n 结尾，例如：
 *   help / key push / key home / hold push 1200 / goto train / row / store / heap
 *   shot / tour 150 / amp / mic / rfsw 1 / ml307 AT
 *   simrow 28 0.38 35      合成 28spm 船体信号（安装偏角 35°）
 *   simrow off
 *   gpsfake 31.2 121.4 17 2  伪造 GPS（起始经纬度、km/h、转向 °/s）
 *   gpsfake off
 *   fix 2                  伪造 fix 类型（0 无 / 1 2D / 2 3D）
 */
#pragma once
#include <stdbool.h>

void dbgcon_init(void);
void dbgcon_poll(void);

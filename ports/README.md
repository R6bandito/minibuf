# MiniBuf 平台移植模板（`ports/`）

因为全库只有 `src/mb_buf.c` 中的 **3 个函数**（`mb_alloc`、`mb_free`、`mb_seg_dup_raw`）进入微临界区，其余模块全部无锁运行，所以把 MiniBuf 移植到裸机或 RTOS 只需通过编译选项 **`-Iports/<平台>`** 选择对应的 **`mb_port.h`**（< 20 行核心宏），**无需修改或删除任何源码文件**。

> [!NOTE]
> 默认宿主 PC 桩已放在 [host/mb_port.h](host/mb_port.h) 而不是 `include/` 目录中，彻底避免 C 编译器对 `#include "mb_port.h"` 的「同目录优先搜索」阴影坑，也防止真机工程漏配移植层时静默编入空临界区。

## 可选模板

| 目录 | 目标平台 | 临界区原语 | ISR 判定 | 延迟回收唤醒示例 |
|---|---|---|---|---|
| [host/mb_port.h](host/mb_port.h) | 宿主 PC 单测（默认） | 无操作桩 / `-DMB_HOST_PTHREAD` | `0` / `-DMB_HOST_SIM_ISR` | 回调透传 |
| [baremetal/mb_port.h](baremetal/mb_port.h) | 裸机 Cortex-M0+/M3/M4/M7/M33 | `__get_PRIMASK()` / `__disable_irq()` / `__set_PRIMASK()` | `__get_IPSR() != 0u` | 置位 `volatile` 标志，主循环调用 `mb_service(4)` |
| [freertos/mb_port.h](freertos/mb_port.h) | FreeRTOS（Cortex-M） | 任务/ISR 双分支：`taskENTER_CRITICAL` / `taskENTER_CRITICAL_FROM_ISR` | `xPortIsInsideInterrupt()`（回退 `__get_IPSR()`） | `vTaskNotifyGiveFromISR` + `ulTaskNotifyTake` |
| [rtthread/mb_port.h](rtthread/mb_port.h) | RT-Thread 3.x/4.x/5.x（Nano/标准版） | `rt_hw_interrupt_disable()` / `rt_hw_interrupt_enable()` | `rt_interrupt_get_nest() != 0u` | `rt_sem_release` + `rt_sem_take` |

## 使用方式

直接二选一：
1. **推荐（零修改源码）**：在编译选项中加入 `-Iports/freertos -Iinclude`（或 `baremetal` / `rtthread` / `host`）；CMake 用户可传 `-DMB_PORT_DIR=ports/freertos`。
2. **拷贝法（IDE 不方便改路径时）**：将目标模板的 `mb_port.h` 复制到你工程自己的配置头目录中。
3. **自定义新平台（空白契约骨架）**：复制 [../include/mb_port_template.h](../include/mb_port_template.h) 到工程配置目录并改名为 `mb_port.h`，删掉 `#error` 行后按注释填空即可。

## 上真机必看的 3 个避坑提醒

1. **绝不要用 RTOS `Mutex` 当临界区**：因为外设 RX/TX DMA 中断回调里会直接调用 `mb_free()`，互斥量不能在 ISR 中加锁。
2. **FreeRTOS 中断优先级**：任何会调用 `mb_free() / mb_attach_ext() / mb_alloc()` 的中断，其数值优先级必须 **`>= configMAX_SYSCALL_INTERRUPT_PRIORITY`**（逻辑优先级不高于 FreeRTOS 管理的最高系统调用优先级）。
3. **Cortex-M7 D-Cache 与 DMA 内存区**：
   - 将所有 `DMA` 池的 `base` 缓冲区放在 **32 字节对齐**、DMA 可访问的 SRAM 中（**不要放进 DTCM**！），且 `blk_size` 设为 32 的倍数；
   - 推荐开启 `-DMB_DMA_CACHE_LINE=32`，让 `mb_init()` / `mb_check()` 自动拦截不对齐的 DMA 池；
   - 带外控制表 `ctrl[]` 放进普通 SRAM 或 DTCM，与 Payload 区天然隔离，避免 `InvalidateDCache` 误丢脏 `ref/bflags`。

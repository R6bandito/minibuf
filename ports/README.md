# MiniBuf 平台移植模板（`ports/`）

因为全库只有 `src/mb_buf.c` 中的 **3 个函数**（`mb_alloc`、`mb_free`、`mb_seg_dup_raw`）进入微临界区，其余模块全部无锁运行，所以把 MiniBuf 移植到裸机或 RTOS 只需替换一个头文件 **`mb_port.h`**（< 20 行核心宏）。

## 可选模板

| 目录 | 目标平台 | 临界区原语 | ISR 判定 | 延迟回收唤醒示例 |
|---|---|---|---|---|
| [baremetal/mb_port.h](baremetal/mb_port.h) | 裸机 Cortex-M0+/M3/M4/M7/M33 | `__get_PRIMASK()` / `__disable_irq()` / `__set_PRIMASK()` | `__get_IPSR() != 0u` | 置位 `volatile` 标志，主循环调用 `mb_service(4)` |
| [freertos/mb_port.h](freertos/mb_port.h) | FreeRTOS（Cortex-M） | 任务/ISR 双分支：`taskENTER_CRITICAL` / `taskENTER_CRITICAL_FROM_ISR` | `xPortIsInsideInterrupt()`（回退 `__get_IPSR()`） | `vTaskNotifyGiveFromISR` + `ulTaskNotifyTake` |
| [rtthread/mb_port.h](rtthread/mb_port.h) | RT-Thread 3.x/4.x/5.x（Nano/标准版） | `rt_hw_interrupt_disable()` / `rt_hw_interrupt_enable()` | `rt_interrupt_get_nest() != 0u` | `rt_sem_release` + `rt_sem_take` |

*(仓库默认的 `include/mb_port.h` 保持为宿主 PC 单测桩，支持 `-DMB_HOST_PTHREAD` 与 `-DMB_HOST_SIM_ISR`。)*

## 使用方式

直接二选一：
1. **覆盖法（最简单）**：将目标模板文件复制覆盖工程里的 `include/mb_port.h`；
2. **搜索路径法（不改源码）**：移除或重命名默认 `include/mb_port.h`，在编译选项中加入 `-Iports/freertos`（或 `baremetal` / `rtthread`）。

## 上真机必看的 3 个避坑提醒

1. **绝不要用 RTOS `Mutex` 当临界区**：因为外设 RX/TX DMA 中断回调里会直接调用 `mb_free()`，互斥量不能在 ISR 中加锁。
2. **FreeRTOS 中断优先级**：任何会调用 `mb_free() / mb_attach_ext() / mb_alloc()` 的中断，其数值优先级必须 **`>= configMAX_SYSCALL_INTERRUPT_PRIORITY`**（逻辑优先级不高于 FreeRTOS 管理的最高系统调用优先级）。
3. **Cortex-M7 D-Cache 与 DMA 内存区**：
   - 将所有 `DMA` 池的 `base` 缓冲区放在 **32 字节对齐**、DMA 可访问的 SRAM 中（**不要放进 DTCM**！）；
   - 带外控制表 `ctrl[]` 放进普通 SRAM 或 DTCM，与 Payload 区天然隔离，避免 `InvalidateDCache` 误丢脏 `ref/bflags`。

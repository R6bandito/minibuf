<p align="center">
  <img src="docs/notes_img/blog_cover_minibuf.png" alt="MiniBuf Banner" width="100%" />
</p>

<h1 align="center">MiniBuf</h1>

<p align="center">
  轻量级、纯静态内存（零 <code>malloc</code>）、支持零拷贝与多段共享的嵌入式 C99 数据缓冲区管理组件
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C-C99-blue.svg" alt="C99" />
  <img src="https://img.shields.io/badge/malloc-zero-success.svg" alt="Zero malloc" />
  <img src="https://img.shields.io/badge/tests-50%2C917%20passed-brightgreen.svg" alt="Tests" />
  <img src="https://img.shields.io/badge/warnings-0-brightgreen.svg" alt="Zero Warnings" />
</p>

---

## 快速开始 · 三个可运行示例

在仓库根目录执行（Linux、CMake 3.16+、C99、pthread）：

```sh
cmake -S . -B build
cmake --build build --target example_baremetal example_rtos_queue example_dma_rx
./build/example_baremetal
./build/example_rtos_queue
./build/example_dma_rx
```

- [裸机主循环](examples/baremetal.c)用默认静态池写入、读回并释放一条传感器数据。
- [任务队列](examples/rtos_queue.c)在两个宿主线程间传递缓冲区指针，演示队满丢弃与等待空位。
- [模拟 DMA RX](examples/dma_rx.c)直接读取环形槽内的切片，最后一个视图释放后才回收槽位。

[独立 GCC 命令、预期输出与上板移植说明](examples/README.md)

## 核心特性

- **描述符、控制头与数据区分离**：`mb_desc_t`（MCU 16 B / 64 位 PC 24 B）独占表示数据视图（`blk / off / len / next / tot_len / flags / state`），支持多视图零拷贝共享与按需写时复制（COW）。
- **带外 4 字节控制表**：完整的 `mb_blk_hdr_t`（`src_id / bflags / ref_or_next`）移出 Payload 区，与数据块按数组下标 1:1 对应，彻底消除 DMA / D-Cache 误伤控制头的风险，支持 O(1) 地址反查与双重释放检测。
- **多级固定块池与双水位**：编译期静态分配、升序选档、O(1) 借还；内置 `reserve`（关键路径保留水位）与 `min_free`（历史最低空闲水位）。
- **混合并发模型**：调用者独占描述符链。池分配、链式选档、引用增减、外部回收和诊断通过端口临界区访问共享元数据。详见[并发修复说明](docs/concurrency-fix.md)。
- **外部内存与 ISR 安全延迟回收**：通过 `mb_ext_t`（偏移 0 内嵌 `mb_blk_hdr_t`）零拷贝接入 Flash 常量、SDRAM 或驱动 DMA 环；ISR 释放非中断安全回调时经侵入式 `reclaim_head` 挂链（永不满、不丢项），由任务上下文 `mb_service()` 按预算排空。
- **零 `malloc` / 零 `printf` 诊断**：提供 `mb_stats()`、`mb_check()`（审计不变式 I1–I7）与回调式 `mb_dump_leaks()`。

---

## 分层架构总览

![MiniBuf 分层架构总览](docs/notes_img/00_architecture_final.png)

---

## 模块一览

| 模块 | 路径 | 职责 |
|---|---|---|
| `mb_pool` | `include/mb_pool.h` · `src/mb_pool.c` | 带外固定块池引擎、LIFO 索引链、双水位、索引↔地址 O(1) 互转 |
| `mb_desc` | `include/mb_desc.h` · `src/mb_desc.c` | 侵入式描述符池、指针范围/对齐校验、非连续状态魔数 |
| `mb_buf` | `include/mb_buf.h` · `src/mb_buf.c` | 全局私有总控 `g_core`、`alloc / free / push / pull / put / trim / reserve`、无锁写检查、`mb_seg_dup_raw` |
| `mb_chain` | `include/mb_chain.h` · `src/mb_chain.c` | 事务式 `mb_alloc_chain`、零拷贝 `mb_cat / mb_split`、支持 `alloc_flags` 与 DMA 继承的 `mb_prepend / mb_append` |
| `mb_share` | `include/mb_share.h` · `src/mb_share.c` | `mb_ref_count`、`mb_clone`、跨段 `mb_slice`、按需 COW `mb_make_writable` |
| `mb_access` | `include/mb_access.h` · `src/mb_access.c` | 零拷贝 `mb_header_ptr`、`mb_copy_out / copy_in`、`mb_pullup`、`mb_linearize`、`mb_compact_small` |
| `mb_ext` | `include/mb_ext.h` · `src/mb_ext.c` | 外部内存控制对象池、`mb_attach_ext`、任务上下文限额排空 `mb_service` |
| `mb_diag` | `include/mb_diag.h` · `src/mb_diag.c` | `mb_stats`、`mb_check`（I1–I7 审计，仅任务上下文）、回调式 `mb_dump_leaks` |

---

## 平台移植模板（`ports/`）

移植到裸机或 RTOS 只需通过 `-Iports/<平台> -Iinclude` 选择对应的 **`mb_port.h`**（< 20 行核心宏），**无需修改或删除任何源码文件**，详见 [ports/README.md](ports/README.md)：

- **宿主 PC 单测（默认）**：[ports/host/mb_port.h](ports/host/mb_port.h)（无操作桩，支持 `-DMB_HOST_PTHREAD` / `-DMB_HOST_SIM_ISR`）
- **裸机 ARM Cortex-M**：[ports/baremetal/mb_port.h](ports/baremetal/mb_port.h)（`PRIMASK` 嵌套保护 + `__get_IPSR()`）
- **FreeRTOS（Cortex-M）**：[ports/freertos/mb_port.h](ports/freertos/mb_port.h)（任务/ISR 双分支临界区 + `vTaskNotifyGiveFromISR` 示例）
- **RT-Thread（Nano / 标准版）**：[ports/rtthread/mb_port.h](ports/rtthread/mb_port.h)（`rt_hw_interrupt_disable/enable` + `rt_sem_release` 示例）
- **自定义新平台骨架**：[include/mb_port_template.h](include/mb_port_template.h)（参考 LVGL `lv_conf_template.h` 模式，带 `#error` 防误编保护）

> [!TIP]
> 默认宿主桩不再放在 `include/` 中，彻底避免 `#include "mb_port.h"` 的同目录优先搜索陷阱，也防止真机工程漏配移植层时静默编入空临界区。

---

## 一行代码快速上手（X-Macro 默认实例）

无需手写 30–40 行静态池数组。只需编辑 [include/mb_pools_def.h](include/mb_pools_def.h) 中的一张表：

```c
/*       X(name,   blk_size, count, reserve, attr,                mem_attr) */
#define MB_POOL_LIST(X)                                                            \
    X(small,   64u,    32u,   2u,   MB_POOL_ATTR_NORMAL, MB_MEM_ATTR_POOL_MEM)     \
    X(mid,    256u,    16u,   2u,   MB_POOL_ATTR_DMA,    MB_MEM_ATTR_POOL_MEM)     \
    X(large, 1536u,     8u,   1u,   MB_POOL_ATTR_DMA,    MB_MEM_ATTR_POOL_MEM)
```

> [!IMPORTANT]
> **必须按 `blk_size` 从小到大（升序）填写！** 例如 `64 → 256 → 1536`。`mb_alloc()` 按表顺序从头扫描匹配首个装得下的池；如果把大池排在小池前面（如 `256 → 64`），初始化时会直接返回 **`MB_E_INVAL`**。

随后编入 `src/mb_easy.c`，在启动处只需包含总头文件 **`minibuf.h`** 并调用一行：

```c
#include "minibuf.h"

MB_INIT_DEFAULT(); /* 等价于 mb_init_default(NULL, NULL) */
```

- 自动生成 32 B 对齐的 Payload 缓冲、带外 4 B `ctrl[]`、`rt`、Flash `const` 配置表、描述符池与外部控制对象池，且自动保证 `src_id == index`；
- 在 Cortex-M7 等带 D-Cache 的 MCU 上，推荐添加编译选项 **`-DMB_DMA_CACHE_LINE=32`**：`mb_init()` / `mb_check()` 会强制校验每个 `MB_POOL_ATTR_DMA` 池的 `base` 与 `blk_size` 均按 32 B 对齐，避免相邻 DMA 块共用 Cache 行；
- 在 STM32F407 / H7 等多内存域 MCU 上，可直接修改 `MB_POOL_LIST(X)` 第 6 列 `mem_attr`（用单标识符宏包住 `__attribute__((section("..."), aligned(...)))`）按池分别指定 `.ccmram` / `.dma_ram` / `.dtcm`，并可覆写 `MB_MEM_ATTR_CTRL` 将带外控制表放进 CCMRAM / DTCM；
- 需要多实例或完全自定义布局时，依然可以直接调用底层 `mb_init(&cfg)`。

---

## 目录结构

```text
minibuf/
├── include/           公共头文件（统一总入口 minibuf.h + 各模块 .h）
├── src/               核心 C99 实现（全仓标准英文注释，0 编译警告）
├── ports/             host / 裸机 / FreeRTOS / RT-Thread 开箱即用 mb_port.h 移植模板
├── examples/          裸机读写、任务队列与模拟 DMA RX
├── tests/             11 套测试，含 50k 差分、6 线程与模拟 ISR、端到端收发
├── docs/              架构设计报告、学习笔记、博客初稿、高清图解与交互回放看板
├── build.ps1          Windows PowerShell 一键编译与分步测试脚本
└── CMakeLists.txt     CMake 构建脚本（C99）
```

---

## 快速构建与测试

### Windows PowerShell（MinGW `gcc`）

```powershell
# 运行 Phase 1 + Phase 2 全量回归（含 50,000 步差分压测）
.\build.ps1

# 分模块运行
.\build.ps1 1       # mb_pool
.\build.ps1 2       # mb_desc
.\build.ps1 3       # mb_buf
.\build.ps1 chain   # mb_chain
.\build.ps1 share   # mb_share
.\build.ps1 access  # mb_access
.\build.ps1 diff    # 50,000 步 Oracle 随机差分压测（输出 build/diff_trace.json）
.\build.ps1 ext     # mb_ext + 模拟 ISR 延迟回收
.\build.ps1 mt      # 6 线程 + 模拟 ISR 并发压力测试
.\build.ps1 diag    # mb_diag 统计 / I1-I7 审计 / 故障注入 / 泄漏转储
.\build.ps1 e2e     # 端到端零拷贝 RX/TX 集成演示
.\build.ps1 easy    # X-Macro 一行启动默认实例演示
.\build.ps1 dma     # DMA Cache 行对齐 + minibuf.h 总入口测试
.\build.ps1 all     # 一键全跑 11 套测试 + 3 个独立示例
```

### CMake

```bash
cmake -B build
cmake --build build
./build/test_m1
./build/test_m3_e2e
```

---

## MVP 测试矩阵（`gcc -std=c99 -Wall -Wextra`，0 错误 0 警告）

| 阶段 | 测试套件 | 验证内容 | 结果 |
|---|---|---|---|
| Phase 1 | `test_m1` | `mb_pool` + `mb_desc` + `mb_buf` 基础与收发演示 | `199 / 199` |
| Phase 2 | `test_m2_chain` | 多段事务分配、拼接、边界/块内拆分、`prepend / append`（含 `FALLBACK_UP`）、多段 `mb_put`、`mb_trim` 单段限制 | `250 / 250` |
| Phase 2 | `test_m2_share` | 引用计数、浅克隆/重传、跨段切片、[COW 提交与回滚](docs/cow-transaction.md) | `236 / 236` |
| Phase 2 | `test_m2_access` | 零拷贝头指针、跨段读写、`pullup / linearize / compact` | `65 / 65` |
| Phase 2 | `test_m2_diff` | 50,000 步平坦数组 Oracle 随机差分压测（含多段 `mb_put`，峰值 38 段 / `ref=13`） | `50,007 / 50,007` |
| Phase 3 | `test_m3_ext` | 外部内存控制池、`attach_ext`、模拟 ISR 延迟回收 | `33 / 33` |
| Phase 3 | `test_m3_mt` | 6 POSIX 线程 + 模拟 ISR，检查多段分配、延迟回收与锁外 `on_error` 回调 | `25 / 25` |
| Phase 3 | `test_m3_diag` | `mb_stats`、`mb_check`（I1/I2/I4/I7 故障注入）、`mb_dump_leaks` | `25 / 25` |
| MVP | `test_m3_e2e` | 端到端零拷贝 RX/TX（RAM+Flash 混链）与 OOM 恢复 | `54 / 54` |
| Easy | `test_easy` | X-Macro 一行启动默认多级池实例（`mb_easy.c`） | `13 / 13` |
| DMA | `test_dma_align` | DMA 池对齐与配置检查 | `10 / 10` |
| **合计** | **11 套通过** | **宿主机回归 + 3 个独立示例** | **`50,917 / 50,917`** |

`mb_trim` 只缩短单段 HEAD 视图，允许共享或只读视图独立缩短。多段链会在检查长度前返回 `MB_E_INVAL`，保留所有段和原有长度。单段请求增大长度仍返回 `MB_E_RANGE`。

---

## 文档与可视化

- [架构设计报告 v0.1](docs/MiniBuf_架构设计_v0.1.md)
- [需求规格说明 v0.2](docs/needs.md)
- [MiniBuf 架构总览与学习笔记（28 张高清图解）](docs/MiniBuf_学习笔记.md)
- [博客初稿：MiniBuf 总体架构全览](docs/MiniBuf_博客初稿.md)
- [交互式 50k 差分压测回放看板（下载/本地浏览器打开）](docs/diff_dashboard.html)
- [原始架构与内存模型图（SVG / PNG / Mermaid）](docs/diagrams/)

![50,000 步差分测试仪表盘](docs/notes_img/25_diff_test_dashboard.png)

## 后续扩展方向（MVP 之后）

- 目标 MCU 真机端口联调与 DWT 最长关中断时间（WCET）实测
- 真实 DMA Scatter-Gather 描述符环与 D-Cache 维护（`E01`）
- 按需扩展：多段 `mb_put / mb_trim`、包队列 `nextpkt`（`E05`）、代际句柄（`E04`）、阻塞分配背压（`E02`）

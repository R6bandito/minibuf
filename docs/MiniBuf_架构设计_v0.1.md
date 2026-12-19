# MiniBuf 初版技术架构设计报告

| 项目 | 内容 |
|---|---|
| 文档版本 | v0.1（第一轮架构分析，对应需求书 v0.2） |
| 阶段 | 架构设计，**不含任何实现代码** |
| 文中标识符 | `mb_xxx` 仅为命名建议，用于指代概念与接口，不构成代码 |
| 图示 | 本文内嵌 Mermaid / ASCII；独立 SVG / PNG 位于 `docs/diagrams/`（索引见第 8 章） |

> 阅读建议：第 3、4、5 章讲内存组织和生命周期，是本文核心；第 6 章是并发方案的独立评估；第 10 章列出需要你拍板的决策与待确认事项。凡标 **【待确认 Qn】** 的地方，本文只给推荐值，不视为最终决定。

---

## 目录

1. 需求理解与设计边界
2. 推荐总体架构
3. 底层内存组织模型
4. 数据结构布局
5. 核心操作与生命周期模型
6. 并发管理方案
7. API 架构设计
8. 架构图及内存模型图索引
9. 开发任务拆解与验收标准
10. 关键设计决策、风险与待确认事项

---

## 1. 需求理解与设计边界

### 1.1 需求归纳

| 编号 | 需求 | 本文对应的设计手段 |
|---|---|---|
| R1 | 高效管理缓冲区及底层内存 | 多级固定块池，O(1) 分配/释放，元数据带外存放 |
| R2 | 申请、释放、资源回收 | 描述符池 + 数据块池，两级回收；外部内存回调回收 |
| R3 | 自定义偏移，Headroom / Tailroom | 描述符以 `off/len` 描述"视图"，数据块提供容量 |
| R4 | 链式拼接 | 描述符单链表，头段保存 `tot_len` |
| R5 | 引用计数与共享 | **引用计数放在数据块上，不放在描述符上**；描述符独占 |
| R6 | 零拷贝 | 指针传递 + 共享视图 + 写时复制（COW）+ 拷贝阈值策略 |
| R7 | 静态内存池、多种内存来源 | "内存源（Source）"抽象：内置池、外部内存，后续可扩展堆 |
| R8 | 多线程安全 | 所有权分区 + 微临界区 + 可选服务上下文（第 6 章） |
| R9 | 外部内存与 DMA | 外部块控制对象、区域属性、Cache 维护和地址转换端口 |

### 1.2 非功能目标（按优先级）

1. **可预测性**：所有热路径操作有界（O(1) 或 O(段数)），没有隐式阻塞，也不会隐式调用 `malloc`。
2. **RAM 占用**：元数据开销控制在 Payload 总量的 3%–8%（典型配置见 3.6）。
3. **运行效率**：单次分配/释放的关中断时间以"几十条指令"计。
4. **可移植性**：核心不依赖 RTOS 和编译器扩展，平台相关部分全部下沉到端口层。
5. **安全性**：非法操作能被检测，检测强度可配置；零拷贝不能以牺牲数据一致性为代价。

### 1.3 设计边界

| 范围内 | 范围外（本版不做） |
|---|---|
| 缓冲区描述、内存池、引用计数、链、共享、零拷贝原语 | 协议栈逻辑（分片、重组、校验和计算） |
| ISR / 多任务下的使用规则与保护机制 | 通用堆分配器（只预留 Source 接口） |
| 外部内存接入、DMA 接入的接口与约束 | 具体 MCU 的 DMA 驱动 |
| 诊断、统计、完整性检查 | 跨进程 / MMU 地址空间隔离 |

### 1.4 基础假设（需确认，见第 10 章）

| 编号 | 假设 |
|---|---|
| A1 | 目标为 32 位 MCU（Cortex-M0+/M3/M4/M7、RISC-V RV32 一类），指针 4 字节 |
| A2 | 默认单核；多核作为扩展 |
| A3 | 单个缓冲区链总长度 ≤ 65535 字节，所以长度字段用 16 位 |
| A4 | 物理地址等于 CPU 地址，即无 MMU；但保留地址转换端口 |
| A5 | 池的规格在编译期确定，内存来自静态数组或链接脚本段 |
| A6 | RTOS 可选：裸机、FreeRTOS、RT-Thread、Zephyr 都要能用 |
| A7 | 部分目标带 D-Cache（如 M7），DMA 缓冲区需要 Cache 维护 |
| A8 | 典型负载是"网络/通信报文类"：大量中小报文，偶有接近 MTU 的大报文 |

---

## 2. 推荐总体架构

### 2.1 核心思想（一句话版）

> **"视图独占、存储共享、共享即只读、热路径直调、慢路径延后。"**

- **视图（Descriptor）**：描述"某段数据从哪里开始、多长、下一段在哪"。任意时刻只有一个所有者，不做引用计数。
- **存储（Data Block）**：真正存放字节的内存块。对它做引用计数，可以被多个视图同时引用。
- **共享即只读**：数据块引用计数大于 1 时，任何视图都不得写入，也不得扩张进 Headroom / Tailroom。
- **热路径直调**：分配、释放、引用计数增减在调用者上下文中执行，用极短临界区保护。
- **慢路径延后**：外部内存回收回调、阻塞等待、审计之类，交给可选的服务上下文（Manager）处理。

### 2.2 分层架构

```mermaid
flowchart TB
    subgraph APP["使用者：应用任务 / 协议栈 / 驱动 / ISR"]
        U1["任务 A"]
        U2["任务 B"]
        U3["驱动 ISR"]
    end

    subgraph API["L4 公共 API 层"]
        A1["分配/释放"]
        A2["偏移/空间"]
        A3["链操作"]
        A4["共享/COW"]
        A5["数据访问"]
        A6["外部内存/DMA"]
        A7["诊断"]
    end

    subgraph CORE["L3 缓冲区核心层 —— 只操作调用者独占的描述符，无锁"]
        C1["Buffer 视图操作<br/>off/len/tot_len"]
        C2["Chain 引擎<br/>cat/split/pullup"]
        C3["Share 引擎<br/>clone/slice/COW"]
    end

    subgraph RES["L2 资源层 —— 共享可变状态，微临界区保护"]
        R1["描述符池"]
        R2["数据块控制与引用计数"]
        R3["Source 分发<br/>pool / ext / heap*"]
        R4["延迟回收队列<br/>侵入式链表"]
    end

    subgraph MEM["L1 内存后端"]
        M1["固定块池引擎 ×N 级"]
        M2["外部内存控制对象池"]
        M3["堆 Source（扩展）"]
    end

    subgraph PORT["L0 端口层"]
        P1["临界区/原子"]
        P2["Cache 维护"]
        P3["地址转换"]
        P4["服务通知/等待"]
        P5["断言/日志/上下文识别"]
    end

    SVC["可选服务上下文 mb_service<br/>外部回收 / 等待者唤醒 / 低水位事件 / 审计"]

    APP --> API --> CORE --> RES --> MEM
    RES --> PORT
    MEM --> PORT
    RES -. "延迟工作" .-> SVC
    SVC --> RES
    SVC --> PORT
```

独立图：`diagrams/svg/F01_layered_architecture.svg`

### 2.3 模块划分与职责

| 模块 | 职责 | 拥有的状态 | 依赖 |
|---|---|---|---|
| `mb_port` | 临界区、Cache、地址转换、服务通知、断言、当前上下文识别（ISR/任务） | 无 | 平台 |
| `mb_cfg` | 编译期配置：池规格、检查等级、并发模式、字段宽度 | 只读常量（可放 Flash） | 无 |
| `mb_pool` | 通用固定块池引擎：带外控制表、空闲链、地址与索引互转、水位统计 | 每个池的运行时状态 | port, cfg |
| `mb_blk` | 数据块控制头、引用计数、写权限判定、按 Source 分发回收 | 数据块控制头 | pool, ext |
| `mb_ext` | 外部内存控制对象池，管理回收回调与延迟回收链 | 外部控制对象池 | port |
| `mb_desc` | 描述符池、描述符状态校验 | 描述符池 | port, cfg |
| `mb_buf` | 单段视图操作：push/pull/put/trim/headroom/tailroom | 无（只操作独占描述符） | desc, blk |
| `mb_chain` | 链操作：cat/split/alloc_chain/pullup/linearize/遍历 | 无 | buf |
| `mb_share` | clone/slice/make_writable | 无 | chain, blk |
| `mb_access` | copy_in/copy_out/header_ptr/迭代器 | 无 | chain |
| `mb_dma` | DMA 映射/解映射、SG 列表生成、Cache 一致性 | 无 | blk, port |
| `mb_svc` | 服务上下文：延迟回收、等待者、低内存事件、审计 | 服务标志与链表头 | ext, pool, port |
| `mb_diag` | 统计、完整性检查、泄漏转储、错误钩子 | 计数器 | 全部（只读） |

```mermaid
flowchart LR
    cfg[mb_cfg] --> pool
    port[mb_port] --> pool
    port --> desc
    port --> ext
    pool[mb_pool] --> blk
    ext[mb_ext] --> blk
    blk[mb_blk] --> buf
    desc[mb_desc] --> buf
    buf[mb_buf] --> chain[mb_chain]
    chain --> share[mb_share]
    blk --> share
    chain --> access[mb_access]
    blk --> dma[mb_dma]
    port --> dma
    ext --> svc[mb_svc]
    pool --> svc
    diag[mb_diag] -.只读.-> pool
    diag -.只读.-> desc
    diag -.只读.-> ext
```

独立图：`diagrams/svg/F02_module_dependency.svg`

### 2.4 关键设计选择速览（详细论证见各章，汇总见 10.1）

| 选择点 | 推荐 | 主要理由 |
|---|---|---|
| 描述符与 Payload | **分离** | 支持独立偏移的共享视图、DMA 区域隔离、外部内存统一抽象 |
| 数据块控制信息位置 | **带外控制表**（不放进 Payload 块头部） | 不污染 DMA Cache 行；块大小可以恰好对齐；能检测二次释放 |
| 内存池 | **N 级固定块池（N 可配，1..8）+ Source 抽象** | 确定性；不预设唯一组织方式 |
| 引用计数对象 | **数据块** | 描述符独占后，链和偏移操作完全无锁 |
| 写权限 | **ref == 1 且非只读且非设备占用** 才可写 | 共享安全的唯一判据，无锁就能判断 |
| 并发 | **混合：所有权分区 + 微临界区 + 可选服务上下文**；候选的"严格 Owner 队列"作为可选模式 | 见第 6 章量化对比 |

---

## 3. 底层内存组织模型

### 3.1 描述符与 Payload 是否分离：方案比较

| 方案 | 结构 | 优点 | 缺点 |
|---|---|---|---|
| S1 内联（lwIP `PBUF_POOL/PBUF_RAM` 式） | `[hdr][payload]` 一次分配 | 一次分配；局部性好；无额外指针 | 共享时所有持有者共用同一组 `off/len`，"一方剥头部，另一方的视图也变了"；Payload 块头部含元数据，DMA 对齐和 Cache 行容易冲突；外部内存需要另一种类型 |
| S2 分离（BSD mbuf+cluster、Linux skb+data 式） | `desc → blk → payload` | 每个持有者有独立视图；Payload 区可放 DMA 专用 RAM；外部内存与池内存同构 | 每次分配多一次池操作；每段多约 4–8 字节 |
| S3 混合 | 小数据内联在描述符中，大数据分离 | 小报文省一次分配 | 两套路径，复杂度和测试量翻倍 |

**推荐 S2，S3 作为后续扩展（E06）**。决定性原因有三个：

1. 需求同时要求"引用计数共享"和"自定义偏移"。只有把视图（off/len）和存储（ref）分开，两者才不冲突。
2. DMA 缓冲区常位于专用 RAM（例如 M7 的 AXI SRAM、非 Cache 区）。描述符留在普通 SRAM 或 DTCM，访问快，也不会和 DMA 争 Cache 行。
3. 外部内存只需要换一种"块控制对象"，描述符和所有上层操作完全复用。

### 3.2 数据块控制信息放在哪里

| 方案 | 说明 | 问题 |
|---|---|---|
| B1 带内块头 | 每个 Payload 块头部放 ref 等字段 | 块头和 DMA 数据共享 Cache 行，RX 做 invalidate 会冲掉 ref；块大小被迫变成"2 的幂 + 头"，对齐浪费 |
| B2 **带外控制表** | 每个池配一张与块一一对应的控制数组：`ctrl[i] ↔ block[i]` | 每块多一个 4 字节表项（放普通 RAM） |
| B3 放在描述符内 | 不独立存 ref | 无法多视图共享 |

**推荐 B2**。索引与地址互转都是 O(1)：

```
block_addr(i)  = pool.base + i * pool.blk_size          （blk_size 为 2 的幂时可用移位）
index(addr)    = (addr - pool.base) / pool.blk_size     （用于 DMA 完成时由地址反查块）
index(ctrl)    = ctrl - pool.ctrl                        （控制项指针反查块）
```

### 3.3 内存池组织：方案比较

| 方案 | 确定性 | 碎片 | RAM 利用率 | 复杂度 | 适用 |
|---|---|---|---|---|---|
| P1 单一规格池 + 链式拼接 | 高 | 无外部碎片 | 小报文浪费大；或者块小、链长 | 最低 | 报文尺寸均匀 |
| P2 **多级固定规格池** | 高 | 无外部碎片，有可控的内部碎片 | 好 | 低 | 报文尺寸多峰分布（最常见） |
| P3 通用堆（first-fit/TLSF） | TLSF 是 O(1) 但常数大 | 有外部碎片 | 最好 | 高 | 尺寸不可预测、非实时 |
| P4 Slab / 每任务缓存 | 高 | 无 | 好 | 中高 | 多核、高并发 |

**推荐：以 P2 为默认组织方式**，把"固定块池引擎"做成通用组件，级数、规格和数量全部可配置（N=1 时退化为 P1）。P3、P4 通过 Source 抽象在后续接入，这样不会把唯一一种池组织方式写死。

### 3.4 推荐的物理内存布局

以下按 3.6 的示例配置绘制。普通 SRAM 只放元数据，DMA 可达区只放 Payload。

```
              普通 SRAM（.bss，CPU 快速访问）                         DMA 可达 RAM（如 .dma_bss，按 32B 对齐）
 ┌──────────────────────────────────────────────┐          ┌─────────────────────────────────────────────────┐
 │ mb_core           全局状态           ~48 B  │          │ Pool0 Payload 区  32 × 128 B   = 4096 B          │
 │ pool_rt[3]        池运行时状态     3×28 B  │          │ ┌────┬────┬────┬────┬─────────────┬────┐        │
 │──────────────────────────────────────────────│   1:1    │ │ b0 │ b1 │ b2 │ b3 │     ...     │b31 │        │
 │ ctrl0[32]  4B/项   ─────────────────────────┼──────────►│ └────┴────┴────┴────┴─────────────┴────┘        │
 │ ctrl1[16]  4B/项   ─────────────────────────┼────┐     │ Pool1 Payload 区  16 × 512 B   = 8192 B          │
 │ ctrl2[16]  4B/项   ─────────────────────────┼──┐ └────►│ ┌────────┬────────┬───────────┬────────┐         │
 │──────────────────────────────────────────────│  │      │ │   b0   │   b1   │    ...    │  b15   │         │
 │ desc_pool[96]     16B/个 = 1536 B           │  │      │ └────────┴────────┴───────────┴────────┘         │
 │ ┌────┬────┬────┬──────────┬────┐            │  │      │ Pool2 Payload 区  16 × 1536 B  = 24576 B         │
 │ │ d0 │ d1 │ d2 │   ...    │d95 │            │  └─────►│ ┌──────────────┬──────────────┬─────┬────────┐  │
 │ └────┴────┴────┴──────────┴────┘            │          │ │      b0      │      b1      │ ... │  b15   │  │
 │ ext_pool[8]       24B/个 = 192 B            │          │ └──────────────┴──────────────┴─────┴────────┘  │
 │ 延迟回收链表头 / 服务标志                    │          └─────────────────────────────────────────────────┘
 └──────────────────────────────────────────────┘
        ▲                                                       外部内存（驱动环形缓冲、Flash 常量、外部 SDRAM）
        │ pool_cfg[3]（只读，可放 Flash）                       由 ext_pool 中的控制对象描述，MiniBuf 不拥有其存储
```

独立图：`diagrams/svg/M01_memory_pool_organization.svg`

**布局原则**

1. 元数据和 Payload **分段放置**。哪个池放进哪个链接段由配置决定（池属性 `attr`：NORMAL / DMA / NONCACHE / CACHED）。
2. Payload 区起始地址按 `max(4, CACHE_LINE, DMA_ALIGN)` 对齐。带 `CACHED|DMA` 属性的池，其 `blk_size` 必须是 Cache 行长度的整数倍，保证**块与块之间不共享 Cache 行**。
3. 池配置（基址、规格、数量、属性）是只读常量，可以放 Flash；只有运行时状态（空闲链头、计数、水位）占 RAM。
4. MiniBuf 自身**不调用 malloc**。所有内存由使用者用静态数组或链接段提供，`mb_init` 只负责切分和建表。

### 3.5 空闲链组织

两种池采用不同的空闲链实现，原因不同：

| 对象 | 空闲链实现 | 理由 |
|---|---|---|
| Payload 块 | **带外索引链**：空闲时 `ctrl[i].ref` 字段复用为 `next_free` 索引（16 位），并置 `FREE` 标志 | 不在 Payload 中写链指针：① DMA 区不被 CPU 元数据写入；② Payload 释放后被误用，也不会破坏空闲链；③ 置 FREE 标志后能 O(1) 检测二次释放 |
| 描述符 | 侵入式指针链：空闲时 `next` 字段作为空闲链指针，`state=FREE` | 描述符在普通 RAM，开销最小；`state` 用特殊位模式做损坏检测 |
| 外部控制对象 | 侵入式指针链（`link` 字段） | 同上 |

```
Pool1 控制表（空闲链示意，free_head = 3）

 idx :    0         1         2         3         4         5
       ┌────────┬────────┬────────┬────────┬────────┬────────┐
 ctrl: │ref=1   │FREE    │ref=2   │FREE    │ref=1   │FREE    │
       │        │nxt=5   │        │nxt=1   │        │nxt=END │
       └────────┴────────┴────────┴────────┴────────┴────────┘
 空闲链: free_head=3 → 1 → 5 → END          free_cnt = 3
 分配：取 free_head（3）→ free_head = ctrl[3].nxt（1）→ ctrl[3] = {ref=1, 清 FREE}
 释放：ctrl[i].nxt = free_head → free_head = i → 置 FREE
```

LIFO 还是 FIFO 可配置：发布版默认 LIFO，Cache 更热；调试版可选 FIFO，**延迟复用**，让释放后误用更容易暴露。

### 3.6 RAM 预算公式与示例

```
RAM_meta  = N_desc × S_desc
          + Σ_i ( N_i × 4 )                      // 带外控制表
          + N_ext × S_ext
          + N_pool × S_pool_rt + S_core
RAM_data  = Σ_i ( N_i × align_up(B_i, ALIGN_i) )
```

| 项 | 数量 × 单位 | 字节 |
|---|---|---|
| 描述符（S_desc=16） | 96 × 16 | 1536 |
| Pool0 控制表 / Payload | 32 × 4 / 32 × 128 | 128 / 4096 |
| Pool1 控制表 / Payload | 16 × 4 / 16 × 512 | 64 / 8192 |
| Pool2 控制表 / Payload | 16 × 4 / 16 × 1536 | 64 / 24576 |
| 外部控制对象（S_ext=24） | 8 × 24 | 192 |
| 池运行时 + 核心 | 3 × 28 + 48 | 132 |
| **合计** | 元数据 2116 / Payload 36864 | **元数据占比 ≈ 5.7%** |

> 描述符数量应大于数据块总数（本例 96 > 64），因为 clone/slice/split 会产生"多个描述符指向同一块"。比例建议取 1.25–2 倍，最终以负载画像为准 **【待确认 Q9】**。

### 3.7 规格选择（Class Selection）

```mermaid
flowchart TD
    S["请求：size, headroom, flags"] --> N["need = headroom + size + tailroom_min"]
    N --> L{"按规格升序遍历池 i"}
    L --> A{"blk_size_i >= need<br/>且 attr 满足 flags（如 DMA）"}
    A -- 否 --> NX["i++"] --> L
    A -- 是 --> R{"free_cnt_i > reserve_i<br/>或 flags 含 PRIO_CRITICAL"}
    R -- 是 --> OK["从池 i 取块"]
    R -- 否 --> F{"允许升级到更大规格？<br/>（策略 FALLBACK_UP）"}
    F -- 是 --> NX
    F -- 否 --> CH
    L -- 遍历结束 --> CH{"flags 含 ALLOW_CHAIN？"}
    CH -- 是 --> C["按最大可用规格分段分配<br/>全部成功才提交，否则回滚"]
    CH -- 否 --> E["返回 MB_E_NOMEM<br/>fail_cnt++，触发低水位事件"]
```

独立图：`diagrams/svg/P00_class_selection.svg`

- `reserve_i`：每个池的**保留水位**。普通请求不能用到最后 `reserve_i` 块，只有 `PRIO_CRITICAL`（如 RX 补环、控制报文）可以，用来防止 TX 洪峰把 RX 饿死。
- 池通常只有 2–4 级，线性扫描的开销比查表更可控，所以不做查找表。

---

## 4. 数据结构布局

> 以下是**字段级布局规格**，不是代码。偏移按 32 位目标、自然对齐给出。凡涉及字段宽度的选择都可配置（见 10.3 Q4/Q5）。

### 4.1 对象关系总览

```mermaid
classDiagram
    class mb_desc {
        +next : desc_ptr
        +blk : blk_hdr_ptr
        +off : u16
        +len : u16
        +tot_len : u16
        +flags : u8
        +state : u8
    }
    class mb_blk_hdr {
        +ref_or_next : u16
        +src_id : u8
        +bflags : u8
    }
    class mb_ext {
        +hdr : mb_blk_hdr
        +base : void_ptr
        +cap : u32
        +free_fn : fn_ptr
        +free_arg : void_ptr
        +link : ext_ptr
    }
    class mb_pool_cfg {
        +base : void_ptr
        +ctrl : blk_hdr_array
        +blk_size : u16
        +count : u16
        +attr : u8
    }
    class mb_pool_rt {
        +free_head : u16
        +free_cnt : u16
        +min_free : u16
        +reserve : u16
        +fail_cnt : u32
    }
    class Payload {
        +bytes : u8[blk_size]
        位于 DMA 或普通 RAM
    }
    mb_desc "N" --> "1" mb_blk_hdr : blk 引用 ref 计数
    mb_desc "0..1" --> "1" mb_desc : next 链
    mb_blk_hdr <|-- mb_ext : src_id = EXT
    mb_pool_cfg "1" *-- "count" mb_blk_hdr : 带外控制表
    mb_pool_cfg "1" *-- "count" Payload : 按索引一一对应
    mb_pool_cfg "1" -- "1" mb_pool_rt
    mb_ext "1" --> "1" Payload : 外部存储 非 MiniBuf 拥有
```

独立图：`diagrams/svg/D01_data_structure_relations.svg`

### 4.2 缓冲区描述符 `mb_desc`（16 字节，发布版）

```
 偏移   0x00            0x04            0x08    0x0A    0x0C    0x0E 0x0F
       ┌───────────────┬───────────────┬───────┬───────┬───────┬────┬────┐
       │     next      │      blk      │  off  │  len  │tot_len│flg │stat│
       │    (ptr 4)    │    (ptr 4)    │ (u16) │ (u16) │ (u16) │(u8)│(u8)│
       └───────────────┴───────────────┴───────┴───────┴───────┴────┴────┘
```

| 字段 | 宽度 | 语义 | 不变式 |
|---|---|---|---|
| `next` | 4 | 已分配：链中下一段；空闲：空闲链指针 | 链无环；尾段为 NULL |
| `blk` | 4 | 指向数据块控制头（池控制项或外部控制对象） | 已分配时非空 |
| `off` | 2 | 数据起点相对**块基址**的偏移，等于 Headroom | `off + len ≤ cap(blk)` |
| `len` | 2 | 本段有效字节数 | 可为 0（预留型空缓冲区） |
| `tot_len` | 2 | 整条链的总长度，**仅头段有效** | 头段：`tot_len = Σ len` |
| `flags` | 1 | bit0 `HEAD`；bit1 `VIEW_RO`（本视图强制只读）；bit2 `DEV`（交给设备）；bit3–7 预留 | — |
| `state` | 1 | `FREE=0x00`、`OWNED=0x5A`、`QUEUED=0xC3`（严格模式在途）、`DEV=0x96` | 用非连续的位模式检测野指针和损坏 |

**为什么只在头段保存 `tot_len`**：lwIP 在每段都维护 `tot_len`，所以 cat/split 必须更新整条链。本设计只在头段维护，cat 的代价是 O(头链段数)，因为要找尾；split 只需重算两个头。代价是"拿着中间段的指针时读不到总长"，这正好符合"只有头段代表一个缓冲区"的所有权语义。

**调试扩展（检查等级 2，+8 字节，共 24 字节）**

```
 0x10  magic(u16)='MB'  | gen(u8) | owner(u8)    // 代际 + 所有者任务标签
 0x14  alloc_site(u32)                          // 分配点（返回地址或文件/行号 ID）
```

### 4.3 数据块控制头 `mb_blk_hdr`（4 字节，池块的带外控制表项）

```
 偏移   0x00            0x02    0x03
       ┌───────────────┬───────┬───────┐
       │  ref / nxt    │src_id │bflags │
       │    (u16)      │ (u8)  │ (u8)  │
       └───────────────┴───────┴───────┘
```

| 字段 | 语义 |
|---|---|
| `ref / nxt` | 已分配：引用计数 1..65535；空闲（`bflags.FREE=1`）：空闲链下一项索引，`0xFFFF` 为链尾 |
| `src_id` | 来源：`0..N-1` 为池编号，`0xFE` 为堆（扩展），`0xFF` 为外部内存 |
| `bflags` | bit0 `FREE`；bit1 `RO`（存储只读，如 Flash）；bit2 `DMA`（设备可达）；bit3 `CACHED`（需要 Cache 维护）；bit4 `DEV_OWNED`（DMA 正在写）；bit5 `EXT`；bit6 `FREE_ISR_SAFE`（外部回调可在 ISR 执行）；bit7 `RECLAIM_PENDING` |

块的基址和容量**不存储**，按 `src_id` 现算：

```
池块：  base = pool_cfg[src_id].base + (hdr - pool_cfg[src_id].ctrl) × blk_size
        cap  = pool_cfg[src_id].blk_size
外部块：base = ext.base，cap = ext.cap        （hdr 是 mb_ext 的首成员）
```

**写权限判定（全局唯一判据）**

```
writable(desc) :=  !(desc.flags & VIEW_RO)
               &&  desc.blk.ref == 1
               &&  !(desc.blk.bflags & (RO | DEV_OWNED))
```

这个判据**无需加锁**：一个持有 ref 的所有者看到 `ref==1`，就说明它是唯一持有者，此时别人没有引用可以拿来 clone，所以 ref 不会被并发增加；并发减少只可能把 2 变 1，只会让判定更保守。

### 4.4 外部内存控制对象 `mb_ext`（24 字节）

```
 偏移   0x00     0x04       0x08       0x0C       0x10       0x14
       ┌────────┬──────────┬──────────┬──────────┬──────────┬──────────┐
       │ hdr(4) │ base(4)  │  cap(4)  │free_fn(4)│free_arg(4)│ link(4) │
       └────────┴──────────┴──────────┴──────────┴──────────┴──────────┘
```

| 字段 | 语义 |
|---|---|
| `hdr` | 与池块相同的控制头，`src_id=0xFF`、`bflags.EXT=1`，所以描述符的 `blk` 可以统一指向它 |
| `base/cap` | 外部存储的地址和容量 |
| `free_fn/free_arg` | 最后一个引用释放时调用，把存储归还给它的真正主人；可为空（如 Flash 常量） |
| `link` | 空闲时作空闲链；`ref→0` 且需要延迟回调时作延迟回收链 |

### 4.5 池配置与运行时状态

```
mb_pool_cfg（只读，可放 Flash，20 B）           mb_pool_rt（RAM，16 B + 可选统计）
 0x00 base      ptr   Payload 区基址              0x00 free_head  u16
 0x04 ctrl      ptr   控制表基址                  0x02 free_cnt   u16
 0x08 blk_size  u16                              0x04 min_free   u16   历史最低水位
 0x0A count     u16                              0x06 reserve    u16   保留水位（可运行时调）
 0x0C blk_shift u8    2 的幂时可移位，否则 0xFF   0x08 fail_cnt   u32
 0x0D attr      u8    NORMAL/DMA/NONCACHE/CACHED  0x0C alloc_cnt  u32   （统计开关）
 0x0E align     u8    log2 对齐
 0x0F src_id    u8
 0x10 rsv       u32
```

### 4.6 全局核心 `mb_core`（约 48 字节）

| 字段 | 说明 |
|---|---|
| `pool_cfg*`, `pool_rt*`, `npools` | 池表 |
| `desc_free`, `desc_free_cnt`, `desc_min_free`, `desc_total` | 描述符池 |
| `ext_free`, `ext_free_cnt` | 外部控制对象池 |
| `reclaim_head` | 待服务上下文处理的外部块（侵入式，经 `link` 串起） |
| `svc_flags` | `RECLAIM_PENDING`、`LOW_MEM`、`WAITERS` 等事件位 |
| `err_cnt`, `last_err`, `hooks*` | 诊断 |

### 4.7 DMA 散列表项 `mb_sg`（8 字节，由调用者提供数组）

```
 0x00 dev_addr u32   经端口地址转换后的设备地址
 0x04 len      u16
 0x06 flags    u16   LAST 等
```

### 4.8 关键不变式（测试和审计都以此为准）

| 编号 | 不变式 |
|---|---|
| I1 | 已分配描述符：`0 ≤ off` 且 `off + len ≤ cap(blk)` |
| I2 | 头段：`tot_len = Σ len`（遍历整链）；非头段 `HEAD=0` |
| I3 | 每个已分配描述符**恰好一个所有者**；非头段只能通过其头段间接拥有 |
| I4 | `blk.ref` = 指向该块的已分配描述符数 + 内部持有数（如 DMA 环直接持有） |
| I5 | `writable ⇒ ref == 1` |
| I6 | `ref == 0` ⇔ 块位于空闲链或延迟回收链（不会两者都不在） |
| I7 | 各池 `free_cnt` = 空闲链长度；`Σ 已分配 + free_cnt = count` |
| I8 | 带 `DEV_OWNED` 的块，CPU 侧不得读写 Payload |

---

## 5. 核心操作与生命周期模型

### 5.1 所有权模型（全系统的"宪法"）

| 规则 | 内容 |
|---|---|
| O1 独占视图 | 缓冲区（头段描述符）任意时刻只有一个所有者：某个任务、ISR、驱动或 MiniBuf 内部 |
| O2 显式转移 | 把指针放进 RTOS 队列、请求或 DMA 环，等于转移所有权；发送方此后**不得再访问**该指针 |
| O3 借用 | 函数参数标为"借用"时，调用期间被调者可读或改视图，但不保留；返回后所有权仍在调用者 |
| O4 消费 | 函数参数标为"消费"时，**仅在成功时**所有权转给被调者；失败时仍归调用者（`mb_free` 除外，它永远消费） |
| O5 共享只读 | 一个块被多个视图引用时，所有视图都只读；需要写就显式 `make_writable`（COW） |
| O6 设备占用 | 交给 DMA 写入的块标记 `DEV_OWNED`，完成前 CPU 不可访问 |
| O7 不留弱引用 | 任何长期保存 Payload 地址的实体（DMA 环、协议重传队列）都必须持有一个引用，不允许"只存裸指针" |

> 关键洞察：并发正确性的根基是这套所有权规则，不是锁或串行化。第 6 章会论证：即使采用候选的"Owner Manager 串行化"，Payload 安全也同样完全依赖这些规则。

### 5.2 生命周期状态机

**描述符**

```mermaid
stateDiagram-v2
    [*] --> FREE : mb_init 建池
    FREE --> OWNED : alloc / clone / slice / split / ext_attach
    OWNED --> OWNED : push pull put trim cat 所有权转移 O2
    OWNED --> DEV : dma_rx_post / dma_tx_map
    DEV --> OWNED : dma_rx_complete / dma_tx_unmap
    OWNED --> QUEUED : 严格模式提交请求
    QUEUED --> OWNED : 请求完成 回复
    OWNED --> FREE : mb_free 或 cat 后被吸收的头标记清除
    QUEUED --> FREE : 异步 free 请求执行
    FREE --> FREE : 二次释放 检测并报错
```

**数据块**

```mermaid
stateDiagram-v2
    [*] --> FREE
    FREE --> EXCL : 分配 ref=1
    EXCL --> SHARED : clone/slice/split ref++
    SHARED --> SHARED : ref++ / ref-- 且 ref>=2
    SHARED --> EXCL : ref-- 至 1
    EXCL --> DEV_RX : dma_rx_post 置 DEV_OWNED
    DEV_RX --> EXCL : dma_rx_complete
    EXCL --> RECLAIM : ref-- 至 0
    RECLAIM --> FREE : 池块 立即归还
    RECLAIM --> PENDING : 外部块 回调不可在当前上下文执行
    PENDING --> FREE : mb_service 调用 free_fn 后归还 ext 控制对象
    note right of EXCL : 仅此状态可写
```

独立图：`diagrams/svg/S01_desc_state.svg`、`diagrams/svg/S02_block_state.svg`

### 5.3 单缓冲区内存布局与偏移操作

```
                     blk.base                                                  blk.base + cap
                        │◄─────────────── cap（块容量，如 512）────────────────────►│
                        ┌──────────────────┬──────────────────────┬──────────────────┐
                        │     Headroom     │        Payload       │     Tailroom     │
                        │  (= off 字节)    │    (= len 字节)      │ (cap-off-len)    │
                        └──────────────────┴──────────────────────┴──────────────────┘
                                           ▲                      ▲
                                 data = base + off           base + off + len

  初始 alloc(size=200, headroom=64)：  off=64,  len=200, tailroom=248
  push(14)  前插以太网头（需可写）：   off=50,  len=214            ← 返回新 data 指针
  pull(14)  剥头（只读视图也允许）：   off=64,  len=200
  put(4)    尾部追加 FCS（需可写）：   off=64,  len=204, tailroom=244
  trim(100) 截断到 100（视图操作）：   off=64,  len=100
```

独立图：`diagrams/svg/M02_single_buffer_layout.svg`

| 操作 | 改变 | 前置条件 | 失败返回 |
|---|---|---|---|
| `push(n)` | off-=n，len+=n，头段 tot_len+=n | writable 且 off ≥ n 且 tot_len 不溢出 | `E_NOROOM` / `E_SHARED` / `E_RO` |
| `pull(n)` | off+=n，len-=n | 第一段 len ≥ n（跨段剥头用 `chain_pull`） | `E_RANGE` |
| `put(n)` | len+=n | writable 且 tailroom ≥ n（作用于尾段） | 同 push |
| `trim(L)` | 截断整链到 L；完全落在 L 之后的段被释放 | L ≤ tot_len | `E_RANGE` |
| `reserve(n)` | off+=n | len == 0 且 writable | `E_STATE` |

**为什么 push/put 要求可写，而 pull/trim 不要求**：pull 和 trim 只缩小视图，不会暴露或改写视图外的字节。push 和 put 会把视图扩张进 Headroom 或 Tailroom，而在共享块上这些区域可能正是**其他视图的数据**，参见 5.5 中 split 的例子。

**push 失败时的零拷贝退路**：`push` 返回 `E_SHARED` 或 `E_NOROOM` 时，调用者可以改用 `mb_prepend(buf, n)`：从小规格池分配一个新的"头部段"挂到链首，原 Payload 不复制。也可以在 push 时带上 `AUTO_PREPEND` 标志自动完成。

### 5.4 分配与释放流程

```mermaid
flowchart TD
    A0["mb_alloc(size, headroom, flags)"] --> A1{"参数检查<br/>need 未超过最大规格？"}
    A1 -- 否 --> AE1["E_INVAL"]
    A1 -- 是 --> A2["规格选择（3.7）→ 池 i"]
    A2 --> A3["临界区 ENTER"]
    A3 --> A4{"desc_free_cnt > 0<br/>且池 i 可用"}
    A4 -- 否 --> A5["临界区 EXIT"] --> AE2["E_NOMEM<br/>统计 / 低水位事件"]
    A4 -- 是 --> A6["弹出描述符 d<br/>弹出块索引 k<br/>ctrl[k] = {ref=1, src=i, 清 FREE}<br/>更新 free_cnt / min_free"]
    A6 --> A7["临界区 EXIT"]
    A7 --> A8["临界区外初始化 d：<br/>next=NULL, blk=&ctrl[k]<br/>off=headroom, len=size<br/>tot_len=size, flags=HEAD<br/>state=OWNED"]
    A8 --> A9["返回 d：所有权归调用者"]
```

```mermaid
flowchart TD
    F0["mb_free(head)：永远消费"] --> F1{"state == OWNED<br/>且 HEAD？"}
    F1 -- 否 --> FE["报错：二次释放 / 野指针 / 释放了非头段<br/>按检查等级 断言或计数后返回"]
    F1 -- 是 --> L["seg = head"]
    L --> L1["nxt = seg.next"]
    L1 --> C1["临界区 ENTER（每段一次，保证关中断时间有界）"]
    C1 --> C2["blk.ref--"]
    C2 --> C3{"ref == 0 ?"}
    C3 -- 否 --> C6
    C3 -- 是 --> C4{"src 类型"}
    C4 -- 池 --> C5["块索引压回空闲链，置 FREE"]
    C4 -- 外部 --> X1{"free_fn 为空<br/>或 FREE_ISR_SAFE<br/>或在任务上下文？"}
    X1 -- 否 --> X2["置 RECLAIM_PENDING<br/>挂入 reclaim 链<br/>设 svc_flags"]
    X1 -- 是 --> X3["标记：出临界区后执行回调"]
    C5 --> C6["描述符 state=FREE，压回描述符空闲链"]
    X2 --> C6
    X3 --> C6
    C6 --> C7["临界区 EXIT"]
    C7 --> X4{"有待执行的回调？"}
    X4 -- 是 --> X5["free_fn(arg, base)<br/>之后归还 ext 控制对象"]
    X4 -- 否 --> NX
    X5 --> NX{"nxt != NULL ?"}
    NX -- 是 --> L1x["seg = nxt"] --> L1
    NX -- 否 --> END["完成；若有延迟回收项则通知服务上下文"]
```

独立图：`diagrams/svg/P01_alloc_flow.svg`、`diagrams/svg/P02_free_flow.svg`

**设计要点**

- 描述符和块在**同一个临界区**里弹出，失败时无需回滚。字段初始化放在临界区外，缩短关中断时间。
- 释放按**每段一个临界区**进行，链再长，单次关中断时间也有上界。
- **外部回调永远不在临界区内执行**；不能在 ISR 执行的回调，延迟到服务上下文。
- 链式分配（`ALLOW_CHAIN`）必须全部成功才提交，否则回滚已取得的段，绝不返回半条链。

### 5.5 链式拼接与拆分

```
 cat(A, B)：B 被消费，B 头段的 HEAD 标志清除，A.tot_len += B.tot_len

   A(HEAD) tot=300                          B(HEAD) tot=1000
   ┌──────┐   next   ┌──────┐               ┌──────┐   next   ┌──────┐
   │ A1   │────────►│ A2   │──► NULL        │ B1   │────────►│ B2   │──► NULL
   │len100│          │len200│               │len500│          │len500│
   └──┬───┘          └──┬───┘               └──┬───┘          └──┬───┘
      ▼                 ▼                       ▼                 ▼
    blkX              blkY                    blkZ              blkW

   之后： A1(HEAD, tot=1300) → A2 → B1(非HEAD) → B2 → NULL      （0 字节复制，O(len(A)) 找尾）


 split(A, at=150)：返回尾链 T，切点落在 A2 内部 → 新描述符 T1 共享 blkY，blkY.ref = 2

   A1(HEAD,tot=150) → A2'(off=o, len=50) → NULL
                         │
                         ▼
                      blkY (ref=2)  ←── T1(HEAD, off=o+50, len=150, tot=150) → B1...
                         ▲
              A2' 的 Tailroom 正是 T1 的数据；所以此时 A2' 不可写、不可 put（O5 生效）
```

独立图：`diagrams/svg/M03_chain_share_refcount.svg`（含 cat、split、clone 三种情形）

```mermaid
flowchart TD
    S0["mb_split(head, at, &tail)"] --> S1{"0 < at < tot_len ?"}
    S1 -- 否 --> SE["E_RANGE（不改任何状态）"]
    S1 -- 是 --> S2["遍历找到切点段 seg 与段内偏移 r"]
    S2 --> S3{"r == 0 ?（切点在段边界）"}
    S3 -- 是 --> S4["前一段.next = NULL<br/>tail = seg，置 HEAD"]
    S3 -- 否 --> S5{"拷贝阈值策略：<br/>剩余部分 < COPYBREAK ?"}
    S5 -- 是 --> S6["分配小块并复制尾部 r..len<br/>原块保持独占可写"]
    S5 -- 否 --> S7["分配新描述符 t，blk.ref++<br/>t.off = seg.off + r，t.len = seg.len - r<br/>seg.len = r"]
    S6 --> S8["重算两个头段的 tot_len"]
    S7 --> S8
    S4 --> S8
    S8 --> S9["返回 OK，tail 所有权归调用者"]
```

独立图：`diagrams/svg/P04_split_flow.svg`

### 5.6 共享、克隆与写时复制

| 操作 | 语义 | 新建对象 | 复制 Payload |
|---|---|---|---|
| `clone(buf)` | 整链浅克隆：新描述符链，逐段 `ref++` | 段数个描述符 | 0 |
| `slice(buf, off, len)` | 取子区间视图 | 覆盖区间的段数个描述符 | 0 |
| `make_writable(buf)` | 对每个不可写段：分配新块（保留同样的 Headroom），复制视图数据，原块 `ref--` | 每个共享段一个块 | 仅共享段 |
| `pullup(buf, n)` | 保证前 n 字节在首段连续 | 视情况 | ≤ n |
| `linearize(buf)` | 合并成单段 | 1 个块 | tot_len |

```mermaid
sequenceDiagram
    autonumber
    participant P as 协议任务
    participant MB as MiniBuf
    participant D as 驱动
    Note over P: pkt：H(头部段, blkH) → Y(payload, blkY)<br/>refH=1 refY=1
    P->>MB: clone(pkt)
    MB-->>P: rtx：H' → Y'，refH=2 refY=2（重传队列持有）
    P->>D: 投递 pkt（所有权转移，O2）
    Note over D: DMA 发送期间只读 blkH/blkY<br/>共享块天然不可写，无需额外加锁
    D->>MB: free(pkt)（TX 完成）
    Note over MB: refH=1 refY=1，块未释放
    P->>MB: 超时重传：push(rtx, n)
    MB-->>P: 若 refH==1 → 成功，直接写头部<br/>若仍共享 → E_SHARED，可改用 prepend
    P->>MB: 收到 ACK：free(rtx)
    Note over MB: refH=0 refY=0 → 两块归还各自的池
```

独立图：`diagrams/svg/P05_clone_share_sequence.svg`

### 5.7 零拷贝传递全过程（RX → 协议 → 应用，TX 反向）

```mermaid
sequenceDiagram
    autonumber
    participant ISR as 网卡 ISR
    participant DRV as 驱动
    participant PROTO as 协议任务
    participant APP as 应用任务
    participant MB as MiniBuf 资源层
    Note over DRV,MB: 初始化：驱动按 PRIO_CRITICAL 从 DMA 池预分配 N 个块，dma_rx_post 交给接收环
    ISR->>DRV: 接收完成（第 k 个描述符）
    DRV->>MB: dma_rx_complete(buf, len)：invalidate Cache，清 DEV_OWNED
    DRV->>MB: alloc(PRIO_CRITICAL) 补环
    alt 补环成功
        DRV->>PROTO: 队列发送 buf 指针（4 字节，所有权转移）
    else 补环失败
        DRV->>DRV: 丢弃本报文，复用旧块重新上环（环永不空）
    end
    PROTO->>MB: header_ptr / pull(以太网+IP+UDP 头)：只改 off，0 复制
    PROTO->>APP: 队列发送 buf 指针
    APP->>APP: 读取 Payload（独占）
    APP->>MB: free(buf) → 块归还 DMA 池
    Note over APP,MB: TX 方向：APP alloc(size, headroom=最大协议头) → 写数据 → 交协议 → push 各层头 → 驱动 dma_tx_map → 完成后 free
```

独立图：`diagrams/svg/P06_zero_copy_pipeline.svg`

**零拷贝的边界（"不盲目零拷贝"）**

| 场景 | 风险 | 策略 |
|---|---|---|
| 小报文长期持有大块 | 20 字节的 ACK 占住 1536 字节的块，池很快耗尽 | **COPYBREAK**：长期保留（入队、重传）且 `len < 阈值` 时，复制到小规格块，释放大块 |
| 共享块需要修改 | 破坏其他持有者 | COW（`make_writable`）或 `prepend` 新头部段 |
| 解析跨段头部 | 指针越界读 | `header_ptr(buf, off, len, scratch)`：连续则返回内部指针，跨段则复制到调用者的 scratch |
| 无 SG 能力的 DMA | 链不能直接发送 | `dma_tx_map` 发现段数超过 SG 上限时返回 `E_SEG`，由调用者决定 `linearize` |
| 不可信路径传递 | 接收方越权写 | 发送前设 `VIEW_RO`，或者只传 clone |

### 5.8 外部内存与 DMA 接入

```
 ┌──────────── 普通 SRAM ────────────┐            ┌──────── 驱动私有/外部内存 ────────┐
 │ desc d: blk ─────────────┐         │            │                                    │
 │        off=0, len=1514   │         │            │  rx_ring_buf[k]  (DMA, 32B 对齐)   │
 │ ext e: hdr{ref=1,EXT,    ▼         │  base      │  ┌──────────────────────────────┐  │
 │           DMA,CACHED}  ◄─┘         │ ─────────► │  │   以太网帧 1514 B             │  │
 │        base, cap=1536             │            │  └──────────────────────────────┘  │
 │        free_fn = drv_rx_recycle   │            │                                    │
 │        free_arg = &drv, slot k    │            └────────────────────────────────────┘
 │        link ─► (reclaim 链)       │
 └───────────────────────────────────┘
   最后一个 free → ref=0 → 回调可在 ISR 执行？
        是 → 出临界区后立即 drv_rx_recycle(&drv, base)，ext 控制对象归还 ext_pool
        否 → 挂 reclaim 链 → mb_service 在任务上下文调用回调 → 归还 ext 控制对象
```

独立图：`diagrams/svg/M04_external_dma_memory.svg`

**两种 DMA 接入模式**

| 模式 | 适用 | 做法 |
|---|---|---|
| D1 MiniBuf 拥有 DMA 内存 | 驱动可接受任意地址的接收块 | DMA 池放在 DMA 可达段；驱动直接从池分配，`dma_rx_post` / `dma_tx_map` |
| D2 驱动或硬件拥有内存 | 固定环形缓冲、厂商 HAL 分配的区域、外部 SDRAM、Flash 常量 | `ext_attach` 包装成 MiniBuf，`free_fn` 归还给原主人 |

```mermaid
sequenceDiagram
    autonumber
    participant DRV as 驱动
    participant MB as MiniBuf
    participant PORT as 端口层
    participant HW as DMA 控制器
    Note over DRV,HW: TX
    DRV->>MB: dma_tx_map(buf, sg[], max)
    MB->>MB: 逐段校验：块属性含 DMA；否则 E_NODMA
    MB->>PORT: cache_clean(data, len)（块属性含 CACHED 时）
    MB->>PORT: virt_to_dev(addr)
    MB-->>DRV: 填好 sg[]，返回段数；desc.state=DEV
    DRV->>HW: 启动
    HW-->>DRV: 完成中断
    DRV->>MB: dma_tx_unmap(buf)，state=OWNED
    DRV->>MB: free(buf)
    Note over DRV,HW: RX
    DRV->>MB: dma_rx_post(buf)：要求 writable，置 DEV_OWNED
    MB->>PORT: cache_invalidate(整块)（先丢弃脏行，防止回写覆盖 DMA 数据）
    DRV->>HW: 把 dev_addr 写入接收环
    HW-->>DRV: 接收完成
    DRV->>MB: dma_rx_complete(buf, len)
    MB->>PORT: cache_invalidate(data, len)（清除推测预取的旧行）
    MB-->>DRV: 清 DEV_OWNED，len 生效
```

独立图：`diagrams/svg/P07_dma_sequence.svg`

**DMA 约束清单**

1. 带 `CACHED` 属性的 DMA 池：块起始地址和 `blk_size` 都对齐到 Cache 行，Headroom 和 Tailroom 都在本块内，因此对整块做 invalidate 不会误伤邻块。
2. TX 不需要 `DEV_OWNED`：驱动持有 buf 就是唯一所有者；如果别人也持有 clone，块必然共享、只读。**TX 期间的不可变性由所有权规则自动保证**。
3. RX 需要 `DEV_OWNED`：设备在写，CPU 读到的是旧数据，必须显式禁止访问。
4. 外部块的 Cache 属性由调用者在 `ext_attach` 时声明，MiniBuf 不猜测。

### 5.9 内存耗尽、非法操作与回收

**内存耗尽策略（逐级）**

```mermaid
flowchart LR
    E0["分配失败"] --> E1["升级到更大规格<br/>（可选 FALLBACK_UP）"]
    E1 --> E2["分段链式分配<br/>（可选 ALLOW_CHAIN）"]
    E2 --> E3["保留水位<br/>仅 PRIO_CRITICAL 可用"]
    E3 --> E4["返回 E_NOMEM<br/>fail_cnt++，置 LOW_MEM 事件"]
    E4 --> E5["调用者决策：丢弃 / 背压 / 重试"]
    E4 -.可选扩展.-> E6["mb_alloc_wait(timeout)<br/>阻塞到有块释放（仅任务上下文）"]
```

**非法操作检测矩阵**

| 非法操作 | 检测手段 | 检查等级 | 处理 |
|---|---|---|---|
| 二次释放描述符 | `state != OWNED` | ≥1 | 错误钩子 + 返回，不改状态 |
| 二次释放数据块 | `bflags.FREE` 已置 | ≥1 | 同上 |
| 释放非头段 | `HEAD == 0` | ≥1 | 拒绝 |
| 野指针 | 地址不在描述符池范围或未对齐 | ≥1 | 拒绝 |
| 释放后使用 | 代际 `gen` / `magic` 不匹配；FIFO 延迟复用；释放后填充毒值 | 2 | 断言 |
| 越界偏移 | I1 检查 | ≥1 | `E_RANGE` |
| 写共享块 | `writable()` 为假 | 总是 | `E_SHARED` |
| DMA 期间 CPU 访问 | `DEV_OWNED` | ≥1 | `E_BUSY` |
| ISR 中调用阻塞 API | `port_in_isr()` | 总是 | `E_CONTEXT` |
| 泄漏 | 审计：已分配对象按 `owner/alloc_site` 分组转储 | 2 | 诊断输出 |

检查等级：`0`（发布版，只保留总是检查的项）、`1`（廉价检查，建议默认）、`2`（完整调试）。错误响应统一走 `on_error(code, obj, site)` 钩子，由集成方决定断言、日志、计数还是复位 **【待确认 Q12】**。

---

## 6. 并发管理方案

### 6.1 先识别真正共享的可变状态

把 MiniBuf 的状态按"谁会并发访问"分类，这是评估所有方案的前提：

| 状态 | 是否跨上下文共享 | 理由 |
|---|---|---|
| 描述符字段（next/off/len/tot_len/flags） | **否** | O1 独占规则：只有所有者访问 |
| Payload 字节 | **否**（独占块）/ **只读共享**（共享块） | O5 共享只读 |
| 池空闲链、free_cnt、水位 | **是** | 任何上下文都可能分配或释放 |
| 块引用计数 | **是** | clone 与 free 可能发生在不同上下文 |
| 外部回收链、服务标志 | **是** | ISR 生产，服务上下文消费 |
| 统计计数 | 是（容忍不精确） | — |

**结论：在所有权规则下，真正需要保护的只有"池 + 引用计数 + 回收链"。它们的操作都是 O(1)、十几条指令量级。** 这一点决定了下面的比较结果。

### 6.2 三种方案

```mermaid
flowchart TB
    subgraph A["方案 A：严格 Owner Manager（候选方案）"]
        TA1["任务1"] -->|"req{op,ptr,arg}"| QA[("线程安全请求队列")]
        TA2["任务2"] -->|req| QA
        IA["ISR"] -->|"仅异步 req"| QA
        QA --> MA["MiniBuf Manager<br/>唯一可触碰元数据的上下文"]
        MA -->|reply| TA1
        MA -->|reply| TA2
        MA --> RA[("池 / 引用计数")]
    end
    subgraph B["方案 B：Mutex 保护"]
        TB1["任务1"] --> LB{{"mutex"}}
        TB2["任务2"] --> LB
        IB["ISR ✗ 不能用 mutex"] -.-> LB
        LB --> RB[("池 / 引用计数")]
    end
    subgraph C["方案 C：混合（推荐）"]
        TC1["任务1"] -->|"直接调用<br/>微临界区"| RC[("池 / 引用计数")]
        TC2["任务2"] -->|直接调用| RC
        IC["ISR"] -->|直接调用| RC
        RC -->|"侵入式回收链<br/>不会满"| SC["服务上下文（可选）<br/>外部回收 / 等待者 / 审计"]
    end
```

独立图：`diagrams/svg/C01_concurrency_options.svg`

### 6.3 对候选方案（A）的深入评估

候选方案的出发点是合理的：单一上下文修改元数据，天然没有数据竞争，执行顺序可追踪，也容易审计。下面逐项检查它在需求书点名的各个问题上的表现：

| 问题 | 分析 |
|---|---|
| **请求队列同步** | 队列本身就是共享可变结构，仍需临界区或无锁 MPSC 实现。**锁没有消失，只是从"池操作"移到了"队列操作"**，而两者的临界区长度相当，都是几十条指令 |
| **队列满** | 有界队列可能满。alloc 请求可以失败返回；但 **free 请求不能丢**（丢了就泄漏），也不能在 ISR 中阻塞等待，只能另设一条不会满的通道。这条通道最终就是侵入式链表，也就是方案 C 的机制 |
| **指针所有权** | 提交 `cat(A,B)` 后，如果调用者继续读 A，而 Manager 正在改 `A.next`，就会形成数据竞争。所以必须规定"提交即转移所有权，直到回复"，也就是同步等待。这和 O2 规则完全一样，**Manager 并没有省掉所有权规则** |
| **Payload 访问权限** | 任务读写 Payload 时并不经过 Manager（否则就违背"只传指针"），**Manager 根本不保护 Payload**。Payload 安全仍然只靠 O1/O5 |
| **引用计数** | 如果 ref 只能由 Manager 修改，clone 就要一次往返；如果允许在调用方原子地修改 ref，Manager 就不再是唯一所有者，方案退化成混合方案 |
| **吞吐量** | Manager 是单点。好在单次操作很短，一般不构成瓶颈；批处理释放还能摊薄开销 |
| **延迟** | 一次同步 alloc = 入队 + 唤醒 Manager + 执行 + 回复 + 唤醒调用者，**两次上下文切换**。估算在 Cortex-M4 @168MHz、FreeRTOS 上约 5–20 µs，而临界区直调约 0.2–0.5 µs（数值待实测，任务 T12 / E03 基准） |
| **优先级** | 高优先级任务要等 Manager 执行。为避免优先级反转，Manager 必须设为不低于所有客户的最高优先级，效果等同于"带优先级天花板的锁"，只是代价更高 |
| **ISR 适配** | ISR 无法同步等待回复，**不能在 ISR 中同步分配**。RX 补环这类刚需只能靠预分配池加异步补充，驱动设计复杂度显著上升 |
| **RTOS 适配** | 需要队列、任务、每客户回复通知，裸机环境要另做事件循环 |
| **RAM** | 请求队列（N × 16 B）+ Manager 栈（通常 ≥ 512 B–1 KB）+ 回复同步对象 |
| **回调安全** | 外部 `free_fn` 在 Manager 上下文执行，上下文确定，这是方案 A 的真实优点 |
| **多核 / AMP** | 核间没有一致性原子操作，或元数据只位于某核本地内存时，消息传递是正确的选择，这是方案 A 的另一个真实优点 |

**独立判断**：在单核 MCU 加所有权规则的前提下，方案 A 把"保护十几条指令的 O(1) 操作"换成了"两次上下文切换 + 队列 + 专用任务"，却**没有带来额外的 Payload 安全**，还让 ISR 失去了同步分配能力。它适合做**可选模式**：用于 AMP 多核、需要强审计串行日志、或系统本身已是单事件循环的场合；不适合做默认架构。

### 6.4 三方案量化对比

| 维度 | A 严格 Owner 队列 | B Mutex | C 混合（推荐） |
|---|---|---|---|
| 同步分配延迟（估算） | 5–20 µs | 1–3 µs（无竞争），有竞争时取决于优先级继承 | 0.2–0.5 µs，有上界 |
| ISR 内分配 / 释放 | 仅异步，不能同步分配 | 不可用 | 可用 |
| 对中断延迟的影响 | 小（只有队列自身的临界区） | 无 | 有界的短临界区；可用 BASEPRI 只屏蔽使用 MiniBuf 的中断优先级 |
| 优先级反转 | Manager 必须最高优先级 | 需要优先级继承 mutex | 无（临界区不可抢占且有界） |
| Payload 安全来源 | 所有权规则 | 所有权规则 | 所有权规则 |
| 失败模式 | 队列满、Manager 饿死、回调阻塞导致全局停顿 | 回调重入导致死锁 | 回调不得在临界区内执行（已在设计中规避） |
| 额外 RAM | 队列 + 栈 + 回复对象，约 1–2 KB | mutex 对象 | ≈0；服务上下文可选 |
| 可追踪性 | 最好（单一串行序列） | 一般 | 一般（靠 trace 钩子补齐） |
| AMP 多核 | 好 | 需要自旋锁 | 需要自旋锁和一致性内存 |
| 实现复杂度 | 高（请求封装、异步回复、错误回传） | 低 | 低到中 |

### 6.5 推荐架构：所有权分区的混合方案

```mermaid
flowchart TB
    subgraph L0["第 0 层：所有权分区（无同步）"]
        direction LR
        V1["描述符字段"]
        V2["独占块 Payload"]
        V3["共享块 Payload 只读"]
    end
    subgraph L1["第 1 层：微临界区（任意上下文，含 ISR）"]
        direction LR
        K1["描述符池 pop/push"]
        K2["块池 pop/push"]
        K3["ref++ / ref-- 并判零"]
        K4["回收链 push"]
    end
    subgraph L2["第 2 层：服务上下文（可选，任务或主循环）"]
        direction LR
        G1["外部块延迟回调"]
        G2["阻塞分配等待者唤醒"]
        G3["低水位事件分发"]
        G4["周期审计 / 统计"]
    end
    subgraph L3["第 3 层：严格 Owner 模式（可选编译模式）"]
        direction LR
        H1["请求队列 + Manager<br/>用于 AMP / 审计 / 事件循环系统"]
    end
    L0 -->|"需要资源时"| L1
    L1 -->|"无法就地完成的工作<br/>侵入式链表 + 通知"| L2
    L3 -.替代 L1 的入口.-> L1
```

独立图：`diagrams/svg/C02_hybrid_layers.svg`

**并发模式配置**（同一套 API 与所有权语义，后端可换）**【待确认 Q2】**

| 模式 | 保护手段 | 适用 |
|---|---|---|
| `MB_CONC_NONE` | 无 | 裸机单循环且 ISR 不使用 MiniBuf，或所有调用都在同一个协议线程（例如类似 lwIP tcpip_thread 的结构） |
| `MB_CONC_CRITICAL`（默认） | 端口临界区（PRIMASK/BASEPRI，SMP 时加自旋锁） | 单核 RTOS，ISR 也要用 |
| `MB_CONC_OWNER`（扩展 E03） | 请求队列 + Manager | AMP 多核、强审计、需求书候选场景 |

**临界区设计约束**

1. 临界区内**无循环、无回调、无 Cache 操作、无 memcpy**，指令数有固定上界，验收时测量 WCET。
2. 链操作按段进入或退出临界区，关中断时间不随链长增长。
3. 端口层可用 BASEPRI 只屏蔽"可能调用 MiniBuf"的中断优先级，更高优先级的中断不受影响。
4. 在 Cortex-M3 及以上，ref 增减可以选用 LDREX/STREX 原子操作替代临界区；但池的 pop 涉及"读头并写回"，用 LL/SC 会有 ABA 问题。所以统一使用临界区，作为 MVP 的确定性选择。

**服务上下文与延迟回收（无队列溢出风险）**

```mermaid
sequenceDiagram
    autonumber
    participant ISR as ISR（最后一个持有者）
    participant RES as 资源层（临界区）
    participant PORT as 端口层
    participant SVC as mb_service（任务或主循环）
    participant OWN as 外部内存主人
    ISR->>RES: free(buf)
    RES->>RES: ref-- = 0，外部块回调不可在 ISR 执行
    RES->>RES: ext.link 挂入 reclaim_head（侵入式，不分配内存，不会满）
    RES->>PORT: notify_service()（ISR 安全：任务通知 / 事件位 / 主循环标志）
    PORT-->>SVC: 唤醒
    SVC->>RES: 临界区内摘下整条 reclaim 链
    loop 每个外部块
        SVC->>OWN: free_fn(arg, base)（任务上下文，可阻塞）
        SVC->>RES: ext 控制对象归还 ext_pool
    end
```

独立图：`diagrams/svg/C03_deferred_reclaim.svg`

> 侵入式链表的关键性质：**待处理的对象本身就是队列元素**，所以它不需要额外内存，也永远不会"队列满"。这是对候选方案中"有界请求队列"的直接改进；后续如果启用 `MB_CONC_OWNER`，异步 free 也应走这条通道。

### 6.6 严格 Owner 模式（E03，可选）设计要点

```mermaid
sequenceDiagram
    autonumber
    participant T as 客户任务
    participant Q as 请求队列（有界，仅 alloc 类）
    participant FL as 释放链（侵入式，无界）
    participant M as Manager
    T->>Q: req{op=ALLOC, size, headroom, reply=&slot}
    Note over T: 阻塞在任务通知上
    Q->>M: 出队
    M->>M: 执行（单上下文，无临界区）
    M-->>T: slot = buf，notify(T)
    T->>T: 使用 buf（所有权在 T）
    T->>FL: free(buf)：desc.state=QUEUED，挂释放链（不阻塞、不失败）
    FL->>M: Manager 批量处理释放链
```

| 要点 | 设计 |
|---|---|
| 请求结构（16 B） | `op u8, flags u8, seq u16, obj ptr, arg0 u32, arg1/reply ptr` |
| 同步类操作（alloc、clone） | 有界队列 + 每任务通知；队列满时返回 `E_BUSY` |
| 释放类操作 | 侵入式释放链，用描述符 `next` 串联整条链；`state=QUEUED` 期间调用者不得访问 |
| 纯视图操作（push/pull/cat 等） | **不经过 Manager**，在调用者上下文执行，因为只涉及独占描述符 |
| ISR | 只允许 free 和从预分配保留池取块 |

### 6.7 ISR 与 RTOS 适配规则

| API 类别 | 任务 | ISR | 说明 |
|---|---|---|---|
| alloc / free / clone / slice / split | ✓ | ✓ | 不阻塞 |
| push / pull / put / trim / cat / header_ptr | ✓ | ✓ | 只涉及独占对象 |
| copy_in / copy_out / pullup / linearize / make_writable | ✓ | △ | 允许，但复制耗时与长度成正比，建议 ISR 内避免 |
| ext 回调（非 ISR 安全） | ✓ | 延迟 | 自动转给服务上下文 |
| alloc_wait（阻塞） | ✓ | ✗ | `E_CONTEXT` |
| mb_service | ✓ | ✗ | — |

| RTOS | 临界区 | 服务通知 | 上下文识别 |
|---|---|---|---|
| 裸机 Cortex-M | PRIMASK 或 BASEPRI | 全局标志，主循环轮询 `mb_service` | IPSR |
| FreeRTOS | `taskENTER_CRITICAL` / `taskENTER_CRITICAL_FROM_ISR` | `xTaskNotifyFromISR` | `xPortIsInsideInterrupt` |
| RT-Thread | `rt_hw_interrupt_disable` | `rt_event_send` | `rt_interrupt_get_nest` |
| Zephyr（含 SMP） | `k_spin_lock` | `k_sem_give` / `k_work_submit` | `k_is_in_isr` |

---

## 7. API 架构设计

### 7.1 约定

- **所有权标注**：`[借]` 借用，调用后仍归调用者；`[消]` 消费，**成功时**转给被调者，失败时仍归调用者；`[产]` 产出新对象，所有权归调用者；`[改]` 借用并修改视图。
- **返回约定（推荐，【待确认 Q7】）**：会失败的操作返回错误码，产出对象通过输出参数返回；纯查询的存取器直接返回值。
- **错误码**：`OK`、`E_INVAL`、`E_NOMEM`、`E_NODESC`、`E_RANGE`、`E_NOROOM`、`E_SHARED`、`E_RO`、`E_BUSY`、`E_STATE`、`E_CONTEXT`、`E_SEG`、`E_NODMA`、`E_OVERFLOW`。
- **上下文**：T 表示任务可用，I 表示 ISR 可用，S 表示仅服务上下文可用。

### 7.2 初始化与配置

| 接口 | 参数（方向） | 返回 | 所有权变化 | 上下文 |
|---|---|---|---|---|
| `mb_init` | `cfg`（入，只读配置：池表、描述符池、ext 池、钩子） | 错误码 | 静态内存交给 MiniBuf 管理 | T，仅一次 |
| `mb_set_reserve` | `pool_id`（入），`n`（入） | 错误码 | — | T |
| `mb_set_hooks` | `hooks`（入：on_error/on_low_mem/trace） | 错误码 | — | T |

### 7.3 分配与释放

| 接口 | 参数 | 返回 | 所有权 | 上下文 |
|---|---|---|---|---|
| `mb_alloc` | `size`、`headroom`、`flags`（DMA/PRIO/FALLBACK/CHAIN）（入）；`out`（出） | 错误码 | `[产]` 单段或链 | T/I |
| `mb_alloc_from` | `pool_id`、`size`、`headroom`（入）；`out`（出） | 错误码 | `[产]` | T/I |
| `mb_free` | `buf`（入） | 无；错误走钩子 | `[消]` **永远消费**，NULL 视为空操作 | T/I |
| `mb_ext_attach` | `base`、`cap`、`off`、`len`、`attr`（RO/DMA/CACHED/ISR_SAFE）、`free_fn`、`arg`（入）；`out`（出） | 错误码 | `[产]` 新缓冲区；外部存储的**回收责任**转给 MiniBuf。失败时责任仍在调用者，且**不调用** free_fn | T/I |
| `mb_alloc_wait`（扩展 E02） | 同 `mb_alloc` + `timeout` | 错误码 | `[产]` | T |

### 7.4 偏移与空间

| 接口 | 参数 | 返回 | 所有权 | 前置 |
|---|---|---|---|---|
| `mb_push` | `buf`（改），`n`（入），`flags`（AUTO_PREPEND）（入） | 新数据起点指针或错误 | `[改]` | 可写，Headroom ≥ n |
| `mb_pull` | `buf`（改），`n`（入） | 错误码 | `[改]` | 首段 len ≥ n |
| `mb_put` | `buf`（改），`n`（入） | 追加区起点指针或错误 | `[改]`，作用于尾段 | 可写，Tailroom ≥ n |
| `mb_trim` | `buf`（改），`new_len`（入） | 错误码 | `[改]`；被截掉的整段由 MiniBuf 释放 | new_len ≤ tot_len |
| `mb_reserve` | `buf`（改），`n`（入） | 错误码 | `[改]` | len == 0 且可写 |
| `mb_prepend` | `buf`（改），`n`（入） | 错误码 | `[改]`，内部新建头部段 | — |
| `mb_headroom` / `mb_tailroom` | `seg`（借） | 字节数（不可写时为 0） | `[借]` | — |

### 7.5 链操作

| 接口 | 参数 | 返回 | 所有权 |
|---|---|---|---|
| `mb_cat` | `head`（改），`tail`（入） | 错误码（`E_OVERFLOW`） | `tail [消]`，成功后并入 head |
| `mb_split` | `head`（改），`at`（入）；`tail_out`（出） | 错误码 | `tail [产]` |
| `mb_seg_first` / `mb_seg_next` | `buf` / `seg`（借） | 段指针 | `[借]`，返回的段**不可单独释放** |
| `mb_seg_count` | `buf`（借） | 段数 | — |
| `mb_pullup` | `buf`（改），`n`（入） | 首段连续数据指针或错误 | `[改]`，可能替换或释放内部段 |
| `mb_linearize` | `pbuf`（入/出：指向缓冲区指针的指针），`headroom`（入） | 错误码 | 成功时旧链被消费，`*pbuf` 被替换为新单段；失败时不变 |

### 7.6 共享与写时复制

| 接口 | 参数 | 返回 | 所有权 |
|---|---|---|---|
| `mb_clone` | `buf`（借），`flags`（RO_VIEW）（入）；`out`（出） | 错误码 | `[产]` 新视图；两边从此共享只读 |
| `mb_slice` | `buf`（借），`off`、`len`（入）；`out`（出） | 错误码 | `[产]` |
| `mb_make_writable` | `buf`（改） | 错误码 | `[改]`，共享段被替换为私有副本 |
| `mb_is_writable` | `seg`（借） | 布尔 | — |
| `mb_ref_count` | `seg`（借） | 引用数（诊断用） | — |

### 7.7 数据访问

| 接口 | 参数 | 返回 | 说明 |
|---|---|---|---|
| `mb_data` / `mb_len` / `mb_tot_len` | `seg` 或 `buf`（借） | 指针或长度 | O(1) |
| `mb_header_ptr` | `buf`（借），`off`、`len`（入），`scratch`（出，调用者提供） | 只读指针：连续时指向内部，跨段时指向 scratch | 解析协议头的零拷贝首选 |
| `mb_copy_out` | `buf`（借），`off`、`len`（入），`dst`（出） | 实际复制字节数 | — |
| `mb_copy_in` | `buf`（改），`off`、`len`（入），`src`（入） | 错误码 | 逐段检查可写 |
| `mb_compact_small` | `buf`（改），`threshold`（入） | 错误码 | COPYBREAK：小数据迁到小块 |

### 7.8 DMA

| 接口 | 参数 | 返回 | 所有权 / 状态 |
|---|---|---|---|
| `mb_dma_tx_map` | `buf`（借），`sg[]`（出），`max`（入） | 段数或 `E_SEG`/`E_NODMA` | desc.state → DEV；clean Cache |
| `mb_dma_tx_unmap` | `buf`（借） | 错误码 | DEV → OWNED |
| `mb_dma_rx_post` | `buf`（借），`dev_addr`（出） | 错误码 | 要求可写；置 DEV_OWNED；invalidate |
| `mb_dma_rx_complete` | `buf`（改），`len`（入） | 错误码 | invalidate；清 DEV_OWNED；设置 len/tot_len |
| `mb_from_addr` | `addr`（入） | 块控制头或 NULL | 由地址反查池块（驱动只有地址时使用） |

### 7.9 并发与服务

| 接口 | 参数 | 返回 | 上下文 |
|---|---|---|---|
| `mb_service` | `budget`（入：本次最多处理多少项） | 剩余待处理数 | S |
| `mb_handoff` | `buf`（借），`new_owner_tag`（入） | 错误码 | T/I，检查等级 2 时记录所有者，便于泄漏定位；发布版为空操作 |
| 端口回调 | `crit_enter/exit`、`in_isr`、`notify_service`、`cache_clean/invalidate`、`virt_to_dev`、`assert/log` | — | 由集成方实现 |

### 7.10 诊断

| 接口 | 说明 |
|---|---|
| `mb_stats` | 各池的总量、空闲、最低水位、失败数；描述符和 ext 池同样统计 |
| `mb_check` | 按 4.8 的不变式做完整性审计（O(总对象数)，只在任务上下文） |
| `mb_dump_leaks` | 检查等级 2：列出所有已分配对象的 owner/alloc_site |

---

## 8. 架构图及内存模型图索引

所有 Mermaid 源文件位于 `docs/diagrams/src/*.mmd`，渲染结果位于 `docs/diagrams/svg/` 和 `docs/diagrams/png/`。四张内存模型图（M01–M04）为手工绘制的 SVG，精确表达字节级布局。

| 编号 | 名称 | 对应需求项 | 文件（`svg/` 与 `png/` 下同名） |
|---|---|---|---|
| F01 | 分层总体架构 | A | `F01_layered_architecture` |
| F02 | 模块依赖 | A | `F02_module_dependency` |
| D01 | 数据结构关系 | B | `D01_data_structure_relations` |
| M01 | 内存池组织与描述符 / Payload 对应关系 | C | `M01_memory_pool_organization`（手绘 SVG） |
| M02 | 单缓冲区布局与偏移操作 | C | `M02_single_buffer_layout`（手绘 SVG） |
| M03 | 链式拼接 / 拆分 / 共享 / 引用计数与回收 | C | `M03_chain_share_refcount`（手绘 SVG） |
| M04 | 外部 DMA 内存接入与释放 | C | `M04_external_dma_memory`（手绘 SVG） |
| S01 / S02 | 描述符、数据块状态机 | D | `S01_desc_state`、`S02_block_state` |
| P00 | 规格选择 | D | `P00_class_selection` |
| P01 / P02 | 分配、释放流程 | D | `P01_alloc_flow`、`P02_free_flow` |
| P04 | 拆分流程 | D | `P04_split_flow` |
| P05 | clone 共享时序 | D | `P05_clone_share_sequence` |
| P06 | 零拷贝收发管线 | D | `P06_zero_copy_pipeline` |
| P07 | DMA 收发时序 | D | `P07_dma_sequence` |
| P08 | 内存耗尽逐级策略 | D | `P08_memory_exhaustion` |
| C01–C03 | 并发方案对比、推荐分层、延迟回收 | E | `C01_concurrency_options`、`C02_hybrid_layers`、`C03_deferred_reclaim` |
| C04 | 严格 Owner 模式时序（扩展 E03） | E | `C04_owner_mode_sequence` |
| T01 | 开发任务依赖图 | 第 9 章 | `T01_task_dependency` |

> 编号说明：P03 预留给"链式分配回滚"流程，本轮未单独成图，内容并入 P00 与 5.4 节。Mermaid 源文件在 `diagrams/src/`，修改文档中的 Mermaid 块后需同步更新对应 `.mmd` 并重新渲染。

---

## 9. 开发任务拆解与验收标准

### 9.1 任务依赖图

```mermaid
flowchart LR
    T00["T00 需求确认<br/>与平台基线"] --> T01["T01 配置与端口层"]
    T01 --> T02["T02 固定块池引擎"]
    T02 --> T03["T03 块控制与引用计数"]
    T01 --> T08["T08 并发层 CRITICAL"]
    T03 --> T04["T04 描述符与单段操作"]
    T04 --> T05["T05 链操作"]
    T05 --> T06["T06 共享与写权限"]
    T05 --> T07["T07 数据访问辅助"]
    T06 --> T07
    T03 --> T09["T09 外部内存与服务上下文"]
    T08 --> T09
    T02 --> T10["T10 诊断与错误处理"]
    T02 --> T11["T11 测试体系"]
    T07 --> T12["T12 MVP 集成验证"]
    T09 --> T12
    T10 --> T12
    T11 --> T12
    T12 --> E01["E01 DMA 映射/SG/Cache"]
    T12 --> E02["E02 阻塞分配/低水位"]
    T12 --> E03["E03 严格 Owner 模式"]
    T12 --> E04["E04 句柄+代际"]
    T12 --> E05["E05 包队列 nextpkt"]
    T12 --> E06["E06 小数据内联/COPYBREAK"]
    T12 --> E07["E07 堆 Source"]
    T12 --> E08["E08 多核/每核缓存"]
    T12 --> E09["E09 RTOS 适配包"]
    T12 --> E10["E10 MISRA 合规"]
    classDef mvp fill:#dff0d8,stroke:#3c763d
    classDef ext fill:#fcf8e3,stroke:#8a6d3b
    class T00,T01,T02,T03,T04,T05,T06,T07,T08,T09,T10,T11,T12 mvp
    class E01,E02,E03,E04,E05,E06,E07,E08,E09,E10 ext
```

独立图：`diagrams/svg/T01_task_dependency.svg`（绿色为 MVP，黄色为扩展）

### 9.2 MVP 子任务

| 任务 | 目标 | 设计内容 | 前置 | 产物 | 验收标准 | 风险 / 待解决 |
|---|---|---|---|---|---|---|
| **T00** 需求确认与平台基线 | 关闭第 10 章的待确认项 | 目标 MCU、RTOS、负载画像、上限尺寸 | — | 确认记录；池规格初稿 | Q1–Q15 均有结论 | 负载画像缺失会导致池规格失准 |
| **T01** 配置与端口层 | 隔离平台差异 | 配置项清单；端口接口语义；主机仿真端口（pthread） | T00 | 配置规格；端口接口规格；主机端口 | 主机端口可跑通全部单测；端口接口无 RTOS 头文件泄漏 | 编译期配置与运行期配置的边界 |
| **T02** 固定块池引擎 | O(1) 确定性块池 | 带外控制表；索引空闲链；地址与索引互转；LIFO/FIFO；水位 | T01 | 池模块与单测 | 分配/释放 WCET 不随池大小变化；二次释放 100% 检出；RAM 符合 3.6 公式 | 非 2 的幂块大小的乘法开销 |
| **T03** 块控制与引用计数 | 统一的块抽象 | 控制头；ref 增减判零；按 src_id 分发回收；writable 判据 | T02 | blk 模块 | 随机 clone/free 1e7 次后 I4/I6 成立且无泄漏 | ref 位宽（u8 或 u16） |
| **T04** 描述符与单段操作 | 视图模型落地 | 描述符池；alloc/free；push/pull/put/trim/reserve；规格选择 | T03 | buf 模块 | 3.7、5.3 所有分支有用例；I1 持续成立 | Headroom 默认值策略 |
| **T05** 链操作 | 零拷贝拼接拆分 | cat/split/alloc_chain 回滚/遍历/tot_len | T04 | chain 模块 | 与"参考模型"（平坦字节数组）做差分测试，内容 100% 一致 | 长链 cat 的 O(n) 查尾 |
| **T06** 共享与写权限 | 安全共享 | clone/slice/make_writable；O5 强制 | T05 | share 模块 | 任何共享段的写操作返回 E_SHARED；COW 后原持有者数据不变 | — |
| **T07** 数据访问辅助 | 协议解析友好 | header_ptr/copy_in/out/pullup/linearize/compact_small | T05、T06 | access 模块 | 跨段与边界用例全覆盖；header_ptr 在连续时 0 复制 | pullup 释放内部段时的所有权细节 |
| **T08** 并发层 CRITICAL | 任意上下文安全 | 临界区布点；每段一个临界区；ISR 规则 | T01 | 并发规格 + 实现 | 主机多线程压力 24h 无不变式违背；目标板测量最长关中断时间 ≤ 目标值 | BASEPRI 优先级划分 |
| **T09** 外部内存与服务上下文 | 外部存储接入 | ext 池；attach；回调上下文判定；reclaim 链；mb_service | T03、T08 | ext、svc 模块 | ISR 释放外部块时回调绝不在 ISR 执行（非 ISR_SAFE）；reclaim 链不丢项 | 回调重入 MiniBuf 的规则 |
| **T10** 诊断与错误处理 | 可观测、可定位 | 检查等级 0/1/2；错误钩子；统计；mb_check；泄漏转储 | T02 起贯穿 | diag 模块 | 5.9 矩阵每项有触发用例 | 检查等级 2 的 RAM 开销 |
| **T11** 测试体系 | 质量门禁 | 单测、差分模型测试、随机操作模糊测试、多线程压力、目标板基准 | T02 起并行 | 测试框架、CI 脚本 | 核心行覆盖 ≥ 90%，分支 ≥ 80%；Sanitizer 无告警 | 主机与目标的行为差异 |
| **T12** MVP 集成验证 | 端到端证明 | 仿真 RX→协议→应用、TX 反向管线；RAM / 时延报告 | T07、T09、T10、T11 | 集成示例 + 评估报告 | 管线 0 次 Payload 复制（计数器证明）；内存耗尽场景可恢复；RAM 报告与公式误差 < 5% | — |

### 9.3 扩展任务（MVP 之后）

| 任务 | 目标 | 前置 | 验收要点 | 主要风险 |
|---|---|---|---|---|
| **E01** DMA 映射 / SG / Cache | 真实 DMA 接入 | T12 | 在带 D-Cache 的目标上 RX/TX 各 1e6 帧无数据损坏 | 平台 Cache 行为差异 |
| **E02** 阻塞分配与低水位 | 背压能力 | T12、T08 | 等待者按优先级唤醒；超时准确 | 释放路径唤醒的开销 |
| **E03** 严格 Owner 模式 | 满足 AMP 和审计场景 | T12 | 与 CRITICAL 模式共用测试集全部通过；给出时延对比基准 | 维护两套后端 |
| **E04** 句柄 + 代际 | 释放后使用可检测 | T12 | 陈旧句柄 100% 检出 | API 形态变化（不可逆，见 Q3） |
| **E05** 包队列 `nextpkt` | 协议重传和驱动队列 | T12 | 描述符 +4 B 可配置 | 和链语义混淆 |
| **E06** 小数据内联 / COPYBREAK | 提升小报文 RAM 效率 | T12 | 小报文场景池占用下降可量化 | 双路径复杂度 |
| **E07** 堆 Source | 尺寸不可预测的负载 | T12 | 与池共存，src_id 正确分发 | 碎片与确定性 |
| **E08** 多核 / 每核缓存 | SMP 扩展性 | E03 或 T08 | 自旋锁版正确性压力测试 | 缓存回流策略 |
| **E09** RTOS 适配包 | FreeRTOS / RT-Thread / Zephyr | T12 | 各平台示例通过 | — |
| **E10** MISRA 合规 | 安全认证需要 | 全部 | 偏离清单 | 侵入式链表的指针转换 |

### 9.4 MVP 与扩展边界

| 能力 | MVP | 扩展 |
|---|---|---|
| 多级固定池、描述符、引用计数、Headroom/Tailroom、链、clone/slice/COW | ✓ | — |
| CRITICAL 并发模式、ISR 使用 | ✓ | — |
| 外部内存 attach 与延迟回收 | ✓ | — |
| DMA 接口**规格**与 Cache 端口桩 | ✓（接口与属性预留） | E01（完整实现） |
| 阻塞分配、低水位事件 | 只做事件位 | E02 |
| 严格 Owner 模式 | ✗（只保证 API 语义兼容） | E03 |
| 句柄 / 代际、nextpkt、内联小数据、堆、多核 | ✗ | E04–E08 |

---

## 10. 关键设计决策、风险与待确认事项

### 10.1 关键设计决策（ADR 摘要）

| 编号 | 决策 | 备选 | 推荐理由 | 可逆性 |
|---|---|---|---|---|
| D1 | 描述符与 Payload 分离 | 内联、混合 | 3.1 | 低（影响全部 API 语义） |
| D2 | 块控制信息带外存放 | 带内块头 | DMA/Cache 安全、对齐好、能检测二次释放 | 中 |
| D3 | 通用固定块池引擎，N 级可配 | 单池、堆 | 确定性；N=1 时兼容单池 | 高（配置层面） |
| D4 | 描述符独占、引用计数在块上 | 描述符引用计数（lwIP 式） | 视图操作无锁；没有"共享视图被他人修改"的问题 | 低 |
| D5 | 共享即只读，写需 COW | 允许写共享块 | 零拷贝不牺牲一致性 | 低 |
| D6 | 并发默认为混合 CRITICAL 模式，严格 Owner 作为可选模式 | 严格 Owner 默认、Mutex | 6.3–6.4 | 中（API 语义已兼容） |
| D7 | MVP 只用静态内存，不调用 malloc | 允许堆 | 可预测性 | 高 |
| D8 | 长度和偏移使用 u16 | u32 | 省 RAM；嵌入式报文足够 | 中（影响结构布局） |
| D9 | 内部指针 + 检查等级，暂不引入句柄 | 句柄 + 代际 | 性能与简单性；E04 保留 | **低（影响 API 形态）** |
| D10 | 消费型 API 仅在成功时消费（free 除外） | 总是消费 | 失败时调用者仍可重试或自行处置，避免隐式泄漏 | 低 |
| D11 | 外部回调永不在临界区执行；非 ISR 安全的回调延迟到服务上下文 | 就地执行 | 防死锁，上下文确定 | 中 |
| D12 | 用侵入式链表承载延迟工作 | 有界请求队列 | 不分配、不会满 | 高 |

### 10.2 主要风险

| 风险 | 影响 | 缓解 |
|---|---|---|
| 使用者违反所有权规则（发送后继续访问） | 数据竞争，难以复现 | 检查等级 2 的 owner 标签与 `mb_handoff`；FIFO 延迟复用；代码评审清单 |
| 池规格与负载不匹配 | 内存耗尽或浪费 | 水位统计；T12 输出调参报告；保留水位 |
| 小报文长期持有大块 | 池耗尽 | COPYBREAK（`mb_compact_small`，E06 增强） |
| 带 Cache 平台上 DMA 一致性问题 | 数据损坏 | 对齐约束 + E01 专项测试 |
| 临界区 WCET 超标 | 中断延迟 | 临界区规则（6.5）+ 目标板测量 |
| 双并发后端的维护成本 | 测试量翻倍 | 共用测试集；E03 推迟到确有需求时再做 |

### 10.3 待确认事项（请逐项给出结论）

| 编号 | 问题 | 影响的设计点 | 本文推荐 / 默认 |
|---|---|---|---|
| **Q1** | 目标 MCU 型号与核数？是否有 D-Cache、DTCM，DMA 能访问哪些 RAM？ | 池属性、对齐、多核 | Cortex-M4/M7 单核 |
| **Q2** | 并发默认模式选择：接受混合方案为默认吗？严格 Owner 模式是否为硬性需求（如出于认证或审计）？ | D6、E03 优先级 | 混合为默认，E03 按需 |
| **Q3** | API 暴露原始指针还是句柄（index + 代际）？ | D9，**不可逆** | 指针；E04 保留 |
| **Q4** | 单缓冲区链最大长度是否可能超过 64 KB？ | D8 | 否，u16 |
| **Q5** | 引用计数上限：u8（255）够吗？ | 控制头布局 | u16，不额外增加 RAM |
| **Q6** | ISR 内是否必须支持分配（如 RX 补环）？ | 并发方案取舍 | 是 |
| **Q7** | 返回约定：错误码 + 输出参数，还是返回指针 + 错误查询？ | 全部 API 形态 | 错误码 + 输出参数 |
| **Q8** | 使用哪些 RTOS？是否必须支持裸机？ | 端口层、服务上下文 | 裸机 + FreeRTOS 优先 |
| **Q9** | 典型负载画像（报文尺寸分布、并发在途数量、峰值速率）？ | 池规格、描述符比例 | 3.6 示例 |
| **Q10** | 池配置是只在编译期，还是需要运行期重配？ | mb_init 语义 | 仅编译期 |
| **Q11** | 外部 `free_fn` 是否允许回调中再调用 MiniBuf API（重入）？ | 服务上下文规则 | 允许 alloc/free，禁止 mb_service 递归 |
| **Q12** | 检测到非法操作时的系统策略：断言停机、记录后继续、还是复位？ | 错误钩子默认行为 | 调试版断言，发布版计数 + 钩子 |
| **Q13** | 是否有功能安全或编码规范要求（MISRA-C、IEC 61508、ISO 26262）？ | 侵入式链表、指针运算方式 | 未知 |
| **Q14** | DMA 控制器是否支持 Scatter-Gather？最大段数是多少？ | dma_tx_map 与 linearize 策略 | 假设支持，上限 4 |
| **Q15** | 是否需要包队列能力（多个报文串成队列，类似 BSD m_nextpkt）？ | 描述符 16 B 还是 20 B | 可选（E05） |

---

*本轮交付到此结束。待 Q1–Q15 有结论后，第二轮将细化：字段位宽的最终定稿、临界区 WCET 预算、池规格计算表，以及 DMA 端口语义。*

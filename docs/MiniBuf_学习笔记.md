# MiniBuf 学习笔记（精简架构速查）

> 边写边记，把厚厚的 [架构设计 v0.1](MiniBuf_架构设计_v0.1.md) 压成随时能翻的口袋版。每搞懂一个关键点或写完一步，就往这里补一条。

---

## 1. 一句话看懂 MiniBuf

**“纸条独占、货箱共享、账本带外、静态零 `malloc`。”**

夹在 `驱动/DMA ↔ 协议栈 ↔ 应用任务` 之间的数据容器：
- 不动数据只挪偏移 → 零拷贝加/剥协议头
- 跨任务只传指针 → 零拷贝流转
- 静态多级固定块池 → O(1) 分配/回收，无碎片

---

## 2. 三件套内存图景

```text
  普通高速 SRAM（账本 + 纸条）                      Payload 区（可放 DMA RAM）
 ┌─────────────────────────────┐                  ┌─────────────────────────┐
 │ 描述符 mb_desc_t (纸条)     │                  │ Pool 块 (货箱，等长切分) │
 │  - blk  ────────────────────┼───┐              │ ┌─────┬─────┬─────┐     │
 │  - off  (数据偏移/Headroom) │   │              │ │ b0  │ b1  │ b2  │ ... │
 │  - len  (有效长度)          │   │              │ └─────┴─────┴─────┘     │
 │  - next (链下一段)          │   ▼              └─────────────────────────┘
 │  - tot_len (仅头段有效)     │  ctrl[0..N-1]              ▲
 └─────────────────────────────┘  mb_blk_hdr_t (4B/块)       │ 1:1 索引对应
                                  - ref_or_next             │
                                  - src_id (所属池编号) ─────┘
                                  - bflags (FREE/DMA/CACHED/RO/DEV_OWNED)
```

| 对象 | 职责 | 关键规则 |
|---|---|---|
| `mb_desc_t`（纸条） | 描述“数据从哪开始、多长、下一段在哪” | 任意时刻**单人独占**，不做引用计数 |
| `mb_blk_hdr_t`（账本项，4 B） | 管一个 Payload 块的状态与引用计数 | 与数据块 **1:1 按索引对应**，带外存放不污染 DMA Cache |
| Payload 块（货箱） | 真正存字节 | `ref > 1` 时**强制只读**；想写就 `COW` 拷一份 |
| `mb_pool_rt_t`（池运行时） | 记空闲链头 `free_head`、空闲数 `free_cnt`、保留水位 `reserve` | `reserve` 给高优先级（如 RX 补环）留保命块 |

*注：`mb_blk_hdr_t` 恒为 4 B；`mb_desc_t` 在 32 位 MCU 上为 16 B，在 64 位 PC 上为 24 B。*

---

## 3. 五层骨架（极简版）

| 层 | 模块 | 干什么 | 并发保护 |
|---|---|---|---|
| L0 | `mb_port` | 临界区、Cache、上下文识别 | 平台相关 |
| L1 | `mb_pool` / `mb_ext` | 固定块池引擎、外部内存控制对象 | 微临界区 |
| L2 | `mb_blk` / `mb_desc` | 引用计数、描述符池、延迟回收链 | 微临界区 |
| L3 | `mb_buf` / `mb_chain` / `mb_share` | `push/pull`、`cat/split`、`clone/COW` | **无锁**（独占描述符） |
| L4 | 公共 API | 对外暴露接口 + `mb_service` 后台处理慢回调 | 按规则调用 |

并发默认策略（方案 C 混合）：热路径短临界区直调（任务和 ISR 都能用），慢操作（非 ISR 安全的外部回调）挂侵入式链表交给 `mb_service` 延后跑。

---

## 4. 关键疑问沉淀（Q&A）

### Q1：`ref_or_next` 借出后被改成引用计数 `ref`，回收时链表不会断吗？
- **不会。** 空闲链是 **LIFO 栈**。块借出时就已经从空闲链上摘掉了，不需要记住旧的 `next`。
- 回收时直接头插回当前链头即可：`hdr->ref_or_next = rt->free_head; rt->free_head = idx;`
- 两种状态互斥（`MB_BF_FREE=1` 存 `next` 索引，`=0` 存 `ref`），零字节浪费。

### Q2：回收时怎么精准找到块号？`push/pull` 挪过偏移不会算错吗？
- **常规路径（有描述符）**：`d->blk` 永远锚定 `&cfg->ctrl[idx]`，滑动的只有 `d->off`，回收时直接做数组指针减法 `idx = hdr - cfg->ctrl`，O(1) 精准命中。
- **裸指针路径（如 DMA 回调只给带偏移的地址）**：因为池内块等长，`(addr - base) / blk_size` 整除会自动舍弃块内余数偏移，同样精准命中 `ctrl[idx]`。

### Q3：静态属性 `MB_BF_DMA / MB_BF_CACHED` 为什么初始化时拷贝到每个 `ctrl[i]`？
- 这样上层只拿到一个 `mb_blk_hdr_t *`，就能立刻查出这块内存能不能给 DMA 用、需不需要维护 Cache，不用再翻回池配置。
- `alloc` 和 `free` 时只能改 `MB_BF_FREE`、`MB_BF_DEV_OWNED`，**不能动静态属性位**。

### Q4：`mb_blk_hdr_t` 是挨着放在每个 Block 前面的吗？
- **不是！** 那是“带内头”（`[头][数据][头][数据]`）。
- MiniBuf 用的是**带外控制表**：所有 `mb_blk_hdr_t` 集中放成独立数组 `ctrl[0..count-1]`，所有 Payload 块紧挨着放成另一块连续数组 `base[0..count*blk_size-1]`，靠**相同下标 `i`** 一一配对。
- 好处：① 元数据不污染 DMA Cache 行；② Payload 块能严丝合缝对齐（比如 32 B / 64 B / 1536 B）；③ `ctrl` 放高速普通 SRAM，`base` 放 DMA 专用 RAM，各得其所。
- 记住三者的角色：`mb_pool_cfg_t` = **只读图纸**（每池 1 份，可放 Flash）；`mb_pool_rt_t` = **每池独立的 Dashboard 仪表盘**（RAM）；`ctrl[]` = **货位登记册**（RAM，4 B/块）。

### Q5：`reserve` 保留水位有什么用？不能全部分完吗？
- **可以全部分完**——传 `reserve = 0` 就完全不保留，用到 `free_cnt == 0`。
- **它是“急诊保留床位”**，用来防 **TX 洪峰饿死 RX / 控制报文**：假设共用 16 块池，普通发包把 16 块全占满，这时对面发来关键 ACK / 心跳 / 急停包，驱动 RX 补环申请不到 1 块就只能丢包甚至死锁。设 `reserve = 3` 后：普通分配用到剩 3 块就拦截（`MB_E_NOMEM`），只有带 `MB_ALLOC_PRIO_CRITICAL` 的请求能动用最后 3 块。
- **为什么放 `rt`（RAM）不放 `cfg`（Flash）？** 方便以后运行期按工况动态调水位（对应 `mb_set_reserve`），也能在 Dashboard 里和 `free_cnt / min_free` 放一起看。

### Q6：`min_free` 怎么理解？有什么用？
- **历史最低空闲水位**（类似 FreeRTOS 的 `HighWaterMark`）：开机到现在最紧张那一刻还剩几块空闲块。
- 规律：**只降不升**（`alloc` 时更新，`free` 时不动），用来留住峰值压力记录。
- 公式：**历史最高并发占用 = `count - min_free`**，压测后一眼判断池子是配大了浪费 RAM、刚好合适，还是快见底需要扩容。

### Q7：Step 1 实现里踩到哪些 C 语言安全细节？
- **指针范围与对齐校验用 `uintptr_t`**：不直接对可能来自池外的野指针做 `hdr - cfg->ctrl`（C 标准中对无关数组指针做比较/减法属未定义行为），同时顺手拦下未按 4 B 对齐的坏指针。
- **地址偏移先转 `size_t` 再相乘**：`cfg->base + (size_t)idx * (size_t)cfg->blk_size`，防止 16 位乘法溢出（如 `1536 * 64` 超过 `uint16_t` 上限）。
- **反向查找拦下 `blk_size == 0`**：避免整除除零；`mb_pool_init` 也提前拦下 `count >= MB_FREE_END`，避免块数撞上 `0xFFFF` 链尾哨兵。

### Q8：`mb_desc_t` 和 `mb_blk_hdr_t` 到底差在哪一层？`next` 串的是什么？
- **一句话分工**：
  - `mb_blk_hdr_t`（底层存储层 L1/L2）= **物理块账本**，管归哪个池、DMA/RO 属性、引用计数 `ref`、空闲索引。
  - `mb_desc_t`（上层视图层 L2/L3）= **提货单 / 视图纸条**，管“看哪段字节（`off/len`）、后面还连着哪一段（`next`）、是不是头段/只读（`flags`）”。**传给协议栈、塞进队列的指针就是 `mb_desc_t *`。**
- **为什么不能合并成一个结构体？** 同一个物理块被多方共享时，`ctrl[i]` 只有 **1 份**（`ref=2`），但上层可以有 **2 张各自独立的纸条**（例如抓包看 `off=0, len=134`，应用剥头后看 `off=34, len=100`），互不篡改且 0 拷贝。
- **`mb_desc_t.next` 的两副面孔（类似 lwIP `pbuf->next`）**：
  - **空闲时（`state == FREE`）**：侵入式空闲栈 `dp.free_head -> d[0] -> d[1] -> ... -> NULL`。
  - **借出时（`state == OWNED`）**：单段包为 `NULL`；多段包串起**同一个包**的多张纸条（`tot_len` 仅头段有效，`flags` 仅头段置 `MB_DF_HEAD`）。
  ```text
    头段 d_A(HEAD, tot=1300)        尾段 d_B(非HEAD)
    [off=0, len=300] ──next──► [off=0, len=1000] ──next──► NULL
          │ blk                      │ blk
          ▼                          ▼
       ctrl[X]                    ctrl[Y]
  ```
  *注意：串“不同包”成包队列是扩展任务 `E05` 的 `nextpkt`，不是 `next`。*
- **为什么 `mb_desc_pool` 用侵入式指针链，而 `mb_pool` 用带外索引链？** Payload 块可能在 DMA RAM，不能写链指针；描述符本身就在普通高速 SRAM，直接复用 `next` 指针实现空闲链，**0 额外开销**。
- **对比记忆**：`desc->next` 串**纸条**（同包多段 / 空闲栈）；`hdr->ref_or_next` 串**账本槽索引**（仅空闲时用，借出后存 `ref`）。

### Q9：侵入式链表和非侵入式链表差别在哪？
- **核心区别**：`next` 指针是“长在业务对象肚子里”（侵入式），还是“额外套个节点外壳指着业务对象”（非侵入式）。
  ```text
  ✗ 非侵入式（需额外分配 node 外壳）：  [next | data*] ──► [对象 A]
  ✓ 侵入式（对象自己就是链表节点）：    [...字段... | next] ──► [对象 B]
  ```
- **对比**：
  - **额外分配**：非侵入式每次入链都要申请 `node` 壳，可能失败/“队列满”；侵入式 **0 额外分配**，只要对象存在就一定能入链，且少一次指针跳转、Cache 更友好。
  - **代价**：侵入式要求对象结构自带指针字段，且**同一根 `next` 同一时刻只能挂在 1 条链上**。
- **MiniBuf 里的三处选择**：
  - `mb_desc_t` 空闲链 → **侵入式**（位于普通 SRAM，直接复用 `next`，0 额外开销）
  - `mb_ext` 延迟回收链（后续）→ **侵入式**（ISR 释放外部块挂入 `reclaim_head`，永不“队列满丢回收”）
  - Payload 数据块 → **带外控制表 `ctrl[]`**（故意不侵入 Payload，避免污染 DMA Cache 或释放后被误写踩爆空闲链）

### Q10：`mb_check_writable` 为什么要查 4 层？为什么它能无锁判断？
- 判定顺序与原因（零拷贝绝不能以踩内存为代价）：
  1. `seg == NULL || seg->blk == NULL` → `MB_E_INVAL`
  2. `MB_BF_DEV_OWNED` → `MB_E_BUSY`（DMA 正在写 RAM，CPU 写会乱码）
  3. `MB_DF_VIEW_RO | MB_BF_RO` → `MB_E_RO`（视图只读授权 / 底层 Flash 常量写会 HardFault）
  4. `ref_or_next != 1` → `MB_E_SHARED`（块被多方共享，`clone`/`split` 下扩张或修改会覆盖别人数据）
- **为什么无需加锁？** 看到 `ref == 1` 就说明全系统只有你手里这一份引用，别人没法拿你的引用去 `clone` 把 `ref` 变大；并发减少只会让 `ref` 变小，不会破坏你的独占性。
- *顺记 `mb_buf.c` 第 1 刀要点*：`mb_alloc` 在临界区内先确认有纸条再借块，出临界区再填字段；`mb_free` 按段独立进出临界区，链再长也不拉长单次关中断时间。

### Q11：`desc->flags` 和 `blk->bflags` 有啥区别？为什么不合并？
- **比喻**：`blk->bflags` = **房子的物理属性**（所有引用者共享一份）；`desc->flags` = **某份租房合同的条款**（一人一份，互不影响）。
- `blk->bflags` 放物理块属性：`FREE` / `RO`（如 Flash）/ `DMA` / `CACHED` / `DEV_OWNED` / `EXT`。
- `desc->flags` 放视图级属性：`HEAD`（是不是本包的头段，`tot_len` 仅头段有效）/ `VIEW_RO`（只约束当前纸条只读，不把整块 RAM 永久变只读）/ `DEV`（本纸条已交硬件发送）。

### Q12：`MB_DF_DEV`（纸条）和 `MB_BF_DEV_OWNED`（物理块）怎么区分？
| 标志 | 场景 | 挂在哪 | 原因 |
|---|---|---|---|
| `MB_DF_DEV` | **TX 发包**（`dma_tx_map`） | 纸条 `desc->flags`（配 `state=DEV`） | 硬件**只读**不改字节！不影响别人继续读共享副本；受管制的只是“这张正在发送的纸条”，在发完 `dma_tx_unmap` 前不准被误释放或挪动视图。 |
| `MB_BF_DEV_OWNED` | **RX 收包**（`dma_rx_post`） | 物理块 `blk->bflags` | 硬件**正在写**新数据，整个物理块处于施工中，CPU 侧谁都不准读也不准写，直到 `dma_rx_complete` 解除。 |

### Q13：`headroom` / `tailroom` 是什么？为什么要先转 `uint32_t` 相加？
- **`headroom`**：业界通用术语（Linux `sk_buff` / DPDK / Zephyr），指**在 Payload 前面预留的空白跑道**（长度等于 `off`），让协议栈逐层 `mb_push` 写协议头时不用搬移 Payload。
  ```text
  |<───────────── 块总容量 blk_size (例: 64 B) ──────────────>|
  ┌────────────────────────┬─────────────────┬───────────────┐
  │        Headroom        │     Payload     │   Tailroom    │
  │      (= off = 42 B)    │  (= len = 14 B) │  (剩余 8 B)    │
  └────────────────────────┴─────────────────┴───────────────┘
                           ▲                 ▲
                      mb_data(pkt)     mb_data + len
  UDP push(8): off 42→34 | IP push(20): off 34→14 | Eth push(14): off 14→0 (0 拷贝!)
  ```
- **常用协议头预留宏**（已放 `include/mb_types.h`）：
  - 原子宏：`MB_HDR_ETH(14)` / `MB_HDR_VLAN(4)` / `MB_HDR_IPV4(20)` / `MB_HDR_IPV6(40)` / `MB_HDR_UDP(8)` / `MB_HDR_TCP_NO_OPT(20)`
  - 组合宏：`MB_HEADROOM_ETH_IPV4_UDP(42)` / `MB_HEADROOM_ETH_IPV4_TCP_NO_OPT(54)` / `MB_HEADROOM_ETH_IPV6_UDP(62)` / `MB_HEADROOM_ETH_IPV6_TCP_NO_OPT(74)`
- **防回绕与上限**：`uint16_t` 上限是 **`65535 B ≈ 64 KB`**。计算 `need = (uint32_t)size + (uint32_t)headroom` 必须先转 `uint32_t`，否则如 `60000 + 10000` 会回绕成 `4464`，误选小块导致越界踩内存。

### Q14：`g_core` 是干嘛的？
- `mb_buf.c` 里的 `static` 全局私有变量，相当于整个 MiniBuf 的 **“总控台 / 中央调度室”**（外部只能经 `mb_core_get()` 只读访问）。
- `mb_init()` 一次性把所有池、纸条池和错误钩子登记进 `g_core`，之后上层调用 `mb_alloc / mb_free` 不必再手动传一堆池参数：
  ```text
                      ┌──────────── mb_core_t g_core (总控台) ────────────┐
   mb_init(&cfg) ────►│ initialized = true                                │
                      │ on_error / err_cnt / last_err   (全局诊断与钩子)  │
                      │ npools = 2                                        │
                      │ desc_pool ──────────────────────► [纸条池 storage]│
                      │ pools    ──► [cfg0, cfg1] (Flash 只读配置数组)    │
                      │ pool_rts ──► [rt0,  rt1 ] (RAM 各池 Dashboard)    │
                      └───────────────────────────────────────────────────┘
                                        ▲               ▲
                      mb_alloc 升序扫描选池             mb_free 按 blk->src_id 找回原池
  ```
- 里程碑 3 还会往 `g_core` 里追加 `ext_pool`（外部内存控制池）和 `reclaim_head`（侵入式延迟回收链头）。

### Q15：要 32 KB 但最大池只有 8 KB 怎么办？
- 里程碑 1 的 `mb_alloc` 只做**单段分配**，超过单块最大规格会返回 `MB_E_NOMEM`。
- **里程碑 2（链操作 `T05`）**会补上 `MB_ALLOC_ALLOW_CHAIN`（链式分配）：把大请求拆成多块用 `next` 串起来：
  ```text
  [头段 d0: HEAD, tot=32768]          [续段 d1]       [续段 d2]       [续段 d3]       [尾段 d4*]
  off=headroom(42), len=8192-42 ─next─►off=0,len=8192─►off=0,len=8192─►off=0,len=8192─►off=0,len=42─►NULL
  ```
- **铁律**：全成功才提交，缺一段就立刻全部回滚并返回 `MB_E_NOMEM`，**绝不返回半条残链**。
- 现有结构已埋好伏笔：`desc->next`、`MB_DF_HEAD`、`tot_len`，以及 `mb_free()` 的逐段 `while` 循环无需重写就能回收多段链。

### Q16：`mb_init` 为什么强制 `cfg->pools[i].src_id == i` 且按 `blk_size` 升序？
- **`src_id == i`**：`mb_blk_hdr_t` 只有 4 B，存不下池指针，只能存 1 B 的 `src_id`。后面 `mb_blk_base / mb_blk_cap / mb_free` 直接拿 `blk->src_id` 当 **`g_core.pools[]` / `g_core.pool_rts[]` 的数组下标** O(1) 定位；开机强校验防止错位把 A 池的块还进 B 池或越界踩内存。
  - *（`0xFE` / `0xFF` 两个特殊值预留给后续的堆和外部内存 Source，不与池下标冲突。）*
- **按 `blk_size` 升序**：`mb_alloc` 从 `i = 0` 往后扫，**第一个装得下的池就是最省内存的池**。
- `cfg->pool_reserves` 允许传 `NULL`，默认所有池保留水位为 `0`。

### Q17：`mb_headroom()` / `mb_tailroom()` 为什么不可写时必须返回 `0`？
- **语义分工**：`seg->off` 是**物理偏移**（纯粹位置数字，只读查询绝不改它）；`mb_headroom(seg)` 回答的是**“我此刻最多能安全往前 `push` 几个字节？”**
- **反例（`split` 共享块）**：`Block Y`（`ref=2`）被切成 `A[0..100)` 与 `B[100..200)`。此时 `B->off == 100`，但前面 100 B **全是 `A` 的数据**，绝不是空白跑道！若直接返回 `100`，调用方往前写协议头就会覆写 `A`。
- **与 Linux `skb_headroom()` 同款用法**：调用方无需再多判 `mb_is_writable()`：
  ```c
  if (mb_headroom(pkt) >= 14) { mb_push(pkt, 14, &hptr); }  // 原地零拷贝加头
  else                        { mb_prepend(pkt, 14); }      // 另挂新头段，不碰共享块
  ```
- `mb_tailroom(seg)` 同理（问“此刻最多能安全往后 `put` 几个字节”）。

---

## 5. 里程碑 1 进度清单

### 三文件分工速览

| 模块 | 角色比喻 | 干什么 | 不管什么 |
|---|---|---|---|
| `src/mb_pool.c` | 单个货仓管理员 | 管**货箱 + 账本**：建账/借还 1 块（3 个）+ 索引与地址互转（3 个） | 不懂 `Headroom`、不懂链表包 |
| `src/mb_desc.c` | 纸条池管理员 | 管**纸条** `mb_desc_t`：初始化、指针校验、弹出/归还 | 不懂数据块内容与大小 |
| `src/mb_buf.c` | 对外总管 | 把**货仓池 + 纸条池**撮合起来，提供 `alloc/free/push/pull/put/trim` | 不暴露底层空闲链细节 |

### Step 1：`src/mb_pool.c`（带外固定块池）✅ `74 passed, 0 failed`
- [x] **1.1** `mb_pool_init`（参数校验、映射静态属性、串空闲链 `0→1→…→0xFFFF`、初始化 `rt`）
- [x] **1.2** `mb_pool_alloc_blk`（保留水位检查 + O(1) 弹链头 + 更新 `min_free`）
- [x] **1.3** `mb_pool_free_blk`（范围校验 + 二次释放检测 + LIFO 头插回收）
- [x] **1.4** `mb_pool_blk_index`（控制头指针 → 块索引）
- [x] **1.5** `mb_pool_blk_base`（控制头指针 → Payload 起始地址）
- [x] **1.6** `mb_pool_hdr_from_addr`（带偏移地址 → 控制头指针）

### Step 2：`src/mb_desc.c`（描述符池）✅ `43 passed, 0 failed`
- [x] **2.1–2.4** `init / is_valid_ptr / pop / push`（侵入式指针空闲链、`uintptr_t` 区间与对齐校验、`state` 二次释放检测）

### Step 3：`src/mb_buf.c`（核心视图 API）✅ `82 passed, 0 failed`（M1 合计 `199 passed, 0 failed`）
- [x] **第 1 刀（3.1–3.3）** `mb_check_writable / mb_is_writable / mb_alloc / mb_free`
- [x] **第 2 刀（3.4–3.8）** `mb_data / mb_len / mb_tot_len / mb_headroom / mb_tailroom`
- [x] **第 3 刀（3.9–3.13）** `mb_push / mb_pull / mb_put / mb_trim / mb_reserve`

---

## 6. 常用命令

```powershell
# 在 E:\minibuf 下执行
.\build.ps1 1   # 只跑 Step 1 (mb_pool)
.\build.ps1 2   # 只跑 Step 2 (mb_desc)
.\build.ps1 3   # 只跑 Step 3 (mb_buf)
.\build.ps1     # 全跑
```

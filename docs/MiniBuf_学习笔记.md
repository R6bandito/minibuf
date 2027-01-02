# MiniBuf 架构总览与学习笔记

> **Phase 1 + Phase 2 完整框架梳理版**（附 Phase 3 T09 通关更新），全部配图位于 `docs/notes_img/`（共 **28 张高清 PNG**），另附可交互压测回放看板 [diff_dashboard.html](diff_dashboard.html)。完整原始设计见 [MiniBuf_架构设计_v0.1.md](MiniBuf_架构设计_v0.1.md)。

---

## 目录

1. [全局鸟瞰与 Phase 1+2 完整框架地图](#1-全局鸟瞰与-phase-12-完整框架地图)
2. [Phase 1：底座三件套（`mb_pool` · `mb_desc` · `mb_buf`）](#2-phase-1底座三件套mb_pool--mb_desc--mb_buf)
3. [Phase 2：完整核心引擎（`mb_chain` · `mb_share` · `mb_access`）](#3-phase-2完整核心引擎mb_chain--mb_share--mb_access)
4. [Phase 1 + Phase 2 API 速查总表](#4-phase-1--phase-2-api-速查总表)
5. [端到端视角：一个数据包的一生](#5-端到端视角一个数据包的一生)
6. [Phase 3 启动快照（`mb_port` · `mb_ext` · `mb_diag`）](#6-phase-3-启动快照mb_port--mb_ext--mb_diag)
7. [高频避坑与全局铁律速查表](#7-高频避坑与全局铁律速查表)
8. [全项目进度总表](#8-全项目进度总表)
9. [常用构建与测试命令](#9-常用构建与测试命令)

---

## 1. 全局鸟瞰与 Phase 1+2 完整框架地图

> **一句话定位：“纸条独占、货箱共享、账本带外、静态零 `malloc`。”**

夹在 `外设驱动 / DMA / ISR ↔ 网络协议栈 ↔ 应用任务` 之间的轻量级 C99 数据容器，核心目标：
- 不动数据只挪偏移 → **零拷贝加/剥协议头**
- 跨任务只传 `mb_desc_t*` 指针 → **零拷贝流转**
- 编译期静态多级固定块池 → **O(1) 分配与回收、无碎片、可预测**

![MiniBuf Phase 1 + Phase 2 完整框架地图](notes_img/26_phase1_2_api_map.png)
![MiniBuf 全景分层架构与当前进度总览](notes_img/00_architecture_overview.png)

### 用你熟悉的 Go 切片秒懂基因

- **同构点**：Go Slice `{ ptr, len, cap }`（共享底层 `backing array`） ≈ MiniBuf `mb_desc_t { blk, off, len }`（共享底层 `Payload` 块）；`b := a[10:50]` ≈ `mb_slice(a, 10, 40, &b)`。
- **MiniBuf 给“Go 切片”多穿了 4 件嵌入式护甲**：

| 维度 | Go Slice | MiniBuf（`mb_desc_t`） |
|---|---|---|
| 底层数组回收 | 靠 **GC** 自动扫 | MCU 无 GC → 靠 **`blk->ref` 引用计数**，归零 O(1) 还回静态池 |
| 共享防踩踏 | **不防！** `b := a[:5]; append(b, 99)` 会覆写 `a[5]` | **死防！** `ref > 1` 时 `push/put` 直接拒绝（`MB_E_SHARED`），需写显式 COW |
| 装不下怎么扩 | 悄悄 `malloc` 2 倍数组 + 全量 `memcpy` | **零隐式 `malloc`** → 用 **`next` 链**串新块 |
| 头部预留 | 只能往后 `append` | 自带 `off / headroom`，**左能 `push` 右能 `put`** |

---

## 2. Phase 1：底座三件套（`mb_pool` · `mb_desc` · `mb_buf`）

> 状态：**✅ 已完成，`199 passed, 0 failed`（0 警告，标准英文注释）**

![三件套内存图景：纸条·账本·货箱](notes_img/01_three_parts_layout.png)

| 模块 | 角色比喻 | 管什么 | 不管什么 | 测试 |
|---|---|---|---|---|
| `src/mb_pool.c` | 单个货仓管理员 | 建账 / 借还 1 块 + 索引↔地址互转 | 不懂 `headroom`、不懂链表包 | `74/74` ✅ |
| `src/mb_desc.c` | 纸条池管理员 | 描述符 `mb_desc_t` 初始化、校验、弹出/归还 | 不懂数据内容与大小 | `43/43` ✅ |
| `src/mb_buf.c` | 对外总管 | `g_core` 单例，撮合池与纸条，提供 `alloc/free/push/pull/put/trim` | 不暴露底层空闲链细节 | `82/82` ✅ |

*注：`mb_blk_hdr_t` 恒为 **4 B**（静态断言锁定）；`mb_desc_t` 在 32 位 MCU 上 **16 B**，64 位 PC 上 **24 B**。*

---

### 2.1 `src/mb_pool.c` — 带外固定块池引擎（L1）

**四要素分工**：
- **`mb_pool_cfg_t`**：只读图纸（每池 1 份，可放 **Flash**，0 RAM 开销）。
- **`mb_pool_rt_t`**：每池独立的 **Dashboard 仪表盘**（RAM：`free_head / free_cnt / min_free / reserve / fail_cnt / alloc_cnt`）。
- **`ctrl[0..count-1]`（`mb_blk_hdr_t`，4 B/块）**：独立货位登记册（普通高速 SRAM）。
- **`base[0..count*blk_size-1]`**：纯净的 Payload 货架区（可放 DMA 专用 RAM，**不写任何元数据**）。

**6 个核心设计要点**：
1. **为什么“带外”而不是“带内”？** 元数据不挨着 Payload 块放，DMA 刷 Cache 绝不冲掉控制头，块大小严丝合缝对齐，还能各放各的 RAM。
2. **`ref_or_next` 互斥复用不会断链**：空闲链是 **LIFO 栈**。块借出时已摘链，不需要记住旧 `next`；回收时直接头插回 `rt->free_head`。（`MB_BF_FREE=1` 存 `next` 索引，`=0` 存引用计数 `ref`。）
3. **回收找块号不受 `off` 偏移影响**：
   - 常规路径：`d->blk` 永远锚定 `&cfg->ctrl[idx]`，O(1) 指针偏移定位；
   - 裸指针路径（如 DMA 回调）：定长块整除 `(addr - base) / blk_size` 自动舍弃块内余数偏移。
4. **静态属性持久化**：初始化时将 `MB_POOL_ATTR_DMA / CACHED` 映射到每个 `ctrl[i].bflags`，后续 `alloc/free` 只能改 `FREE` 和 `DEV_OWNED`，绝不能抹掉静态属性。
5. **双水位 `reserve` & `min_free`**：
   - **`reserve`（急诊床位）**：防 TX 洪峰饿死 RX 补环/控制报文。普通请求剩 `reserve` 块时返回 `MB_E_NOMEM`，只有 `MB_ALLOC_PRIO_CRITICAL` 可突破；传 `0` 则可全部分完；放 `rt` 方便运行期动态调整。
   - **`min_free`（历史最低空闲水位）**：**只降不升**，类似 FreeRTOS `HighWaterMark`。**峰值并发占用 = `count - min_free`**，压测后用于精准定容。
6. **小池 RAM 账本（值不值？）**：32 位 MCU 上多开一个 `32 × 64 B` 小池（2048 B Payload），元数据仅 `16 B (rt) + 128 B (ctrl) = 144 B`（`cfg` 在 Flash 占 0 RAM）。反之若只有 1536 B 大池，一个 14 B 头/ACK 会浪费 **99%** 空间。实战开 **2–4 级** 最香（尺寸均匀如纯 CAN 可配 `N=1`）。

---

### 2.2 `src/mb_desc.c` — 描述符池（L2）

**为什么不能合并 `mb_desc_t` 和 `mb_blk_hdr_t`？**
- `mb_blk_hdr_t`（物理块账本）：管归哪个池、DMA/RO 属性、`ref` 引用计数。
- `mb_desc_t`（视图纸条）：管“看哪段字节（`off/len`）、连哪一段（`next`）、是不是头/只读（`flags`）”。**传给协议栈、塞进队列的指针就是 `mb_desc_t*`。**
- 同一物理块被共享时，`ctrl[i]` 只有 **1 份**（`ref=2`），但上层可以有 **2 张独立偏移的纸条**，互不干扰。

![mb_desc_t.next 的两副面孔](notes_img/02_desc_chain_vs_hdr.png)

- **`next` 两副面孔**（类似 lwIP `pbuf->next`）：空闲时串成侵入式空闲栈；借出时串**同一个包**的多段纸条（串“不同包”是扩展 `E05` 的 `nextpkt`）。
- **状态魔数**：`FREE=0x00 / OWNED=0x5A / QUEUED=0xC3 / DEV=0x96`（非连续位模式，防野指针和内存踩踏）。

![非侵入式链表 vs 侵入式链表](notes_img/03_intrusive_vs_nonintrusive.png)

- **MiniBuf 三处链表选择**：
  - `mb_desc_t` 空闲链 → **侵入式**（位于普通 SRAM，复用 `next`，0 额外开销）
  - `mb_ext` 延迟回收链（Phase 3）→ **侵入式**（ISR 释放外部块挂链，永不“队列满丢回收”）
  - Payload 数据块 → **带外 `ctrl[]`**（故意不侵入 Payload，防污染 DMA Cache 或释放后踩爆空闲链）

---

### 2.3 `src/mb_buf.c` — 总控台与核心视图 API（L2）

#### (1) `g_core` 全局总控台与 `mb_init` 校验

![g_core 全局总控台架构](notes_img/05_g_core_architecture.png)

- `g_core` 是 `mb_buf.c` 内的 `static` 私有单例，外部仅通过 `mb_core_get()` 只读查询。
- **`mb_init` 强防呆**：
  - 强制 **`pools[i].src_id == i`**：`blk->src_id` 直接用作 `pools[]` / `pool_rts[]` 的**数组下标** O(1) 定位（`0xFE/0xFF` 预留给堆和外部内存）。
  - 强制按 **`blk_size` 升序排列**：`mb_alloc` 从 `i=0` 往后扫，首个装得下的池就是最省内存的池。
  - `pool_reserves` 可传 `NULL`（默认全 `0`）。

#### (2) `headroom / tailroom` 与常用协议头宏

![Headroom / Payload / Tailroom 与零拷贝加头](notes_img/04_headroom_tailroom.png)

- **常用协议头宏**（位于 `include/mb_types.h`）：
  - 原子宏：`MB_HDR_ETH(14)` / `MB_HDR_VLAN(4)` / `MB_HDR_IPV4(20)` / `MB_HDR_IPV6(40)` / `MB_HDR_UDP(8)` / `MB_HDR_TCP_NO_OPT(20)`
  - 组合宏：`MB_HEADROOM_ETH_IPV4_UDP(42)` / `MB_HEADROOM_ETH_IPV4_TCP_NO_OPT(54)` / `MB_HEADROOM_ETH_IPV6_UDP(62)` / `MB_HEADROOM_ETH_IPV6_TCP_NO_OPT(74)`
- **容量上限与防回绕**：`uint16_t` 上限 **`65535 B ≈ 64 KB`**；计算 `need = (uint32_t)size + (uint32_t)headroom` 必须先转 `uint32_t`，防 `60000+10000` 回绕成 `4464`。
- **`mb_headroom()` / `mb_tailroom()` 不可写时返回 `0`**：`seg->off` 是物理偏移；`mb_headroom()` 回答的是“**此刻最多能安全往前 `push` 几字节**”（对标 Linux `skb_headroom()`），直接写 `if (mb_headroom(pkt) >= 14) mb_push(...); else mb_prepend(...);` 即可！

#### (3) 四把手术刀：扩要查共享，缩不用查

![四把手术刀方向与扩要查共享铁律](notes_img/07_push_pull_put_trim.png)

- **扩视图（`mb_push` / `mb_put` / `mb_reserve`）**：触及视图外字节且后续会写入 → **必查 `mb_check_writable()`**。
- **缩视图（`mb_pull` / `mb_trim`）**：只缩小自己独占纸条的取景框，不读写 Payload、不影响他人 → **只读/共享也安全**。

#### (4) 无锁写权限判定、双标志分工与复用原语

- **`mb_check_writable()` 四道关卡（顺序）**：
  1. `seg == NULL || seg->blk == NULL` → `MB_E_INVAL`
  2. `MB_BF_DEV_OWNED` → `MB_E_BUSY`（DMA 正在写 RAM）
  3. `MB_DF_VIEW_RO | MB_BF_RO` → `MB_E_RO`（视图只读 / Flash 常量）
  4. `ref_or_next != 1` → `MB_E_SHARED`（共享只读，防 `clone/split` 互相踩踏）
  - **为什么无需加锁？** 看到 `ref == 1` 就说明全系统只有你一份引用，别人没法拿去 `clone` 增大 `ref`；并发减少只会更保守。
- **`blk->bflags`（房子物理属性）vs `desc->flags`（租房合同条款）**：
  - `blk->bflags`：`FREE / RO / DMA / CACHED / DEV_OWNED / EXT`（所有引用者共享）。
  - `desc->flags`：`HEAD`（仅头段有效）/ `VIEW_RO`（仅约束本纸条只读）/ `DEV`（已交硬件 TX）。
- **容易混的一对 DMA 标志**：

| 标志 | 场景 | 挂在哪 | 原因 |
|---|---|---|---|
| `MB_DF_DEV` | **TX 发包** (`dma_tx_map`) | 纸条 `desc->flags` | 硬件**只读**不改字节；受管制的只是这张发送中纸条（`unmap` 前不准释放/挪动） |
| `MB_BF_DEV_OWNED` | **RX 收包** (`dma_rx_post`) | 物理块 `blk->bflags` | 硬件**正在写**新数据，CPU 侧谁都不准读/写整块物理内存 |

- **短临界区纪律**：`mb_alloc()` 在临界区内先查有纸条再借块（异常回滚），出临界区再填字段；`mb_free()` 按段独立进出临界区，链再长也不会拉长单次关中断时间。
- **底层分身原语 `mb_seg_dup_raw(seg, off, len, flags, &out)`**：给 `seg->blk` 分身出 1 张可自定义 `off/len/flags` 的新纸条（拦截 `DEV_OWNED` 与 `ref == 0xFFFF`），实现 **一鱼三吃**：
  - `mb_split`（块中间切）→ 看**后半截**
  - `mb_clone`（浅克隆）→ 看**整段**
  - `mb_slice`（子区间视图）→ 看**任意中间段**

---

## 3. Phase 2：完整核心引擎（`mb_chain` · `mb_share` · `mb_access`）

### 3.1 `src/mb_chain.c`（T05）— 多段链拼拆 ✅ `106 passed, 0 failed`

#### (1) `mb_alloc_chain`：事务式多段分配（例：32 KB 用 8 KB 池）
![mb_alloc_chain 事务式多段分配](notes_img/06_alloc_chain_32kb.png)
- 仅头段留 `headroom`、置 `MB_DF_HEAD` 与 `tot_len`；续段 `off=0, flags=0`；内部自动带 `MB_ALLOC_FALLBACK_UP` 防小池空时错失大池。
- **铁律**：全成功才提交，缺任意一段立刻 `mb_free(head)` 全回滚，**绝不返回半条残链**。

#### (2) `mb_cat(head, tail)`：零拷贝拼接
![mb_cat 零拷贝拼接](notes_img/08_mb_cat.png)
- **所有权铁律**：仅在返回 `MB_OK` 时消费 `tail`（清 `MB_DF_HEAD`、先加 `tot_len` 再清 `0`）；调用方成功后应立刻 `tail = NULL`，绝不再 `mb_free(tail)`。
- 校验 `head`/`tail` 均带 `HEAD` 且 `state == OWNED`（**魔数 ≠ bitmask！**），加 `head == tail` 与遍历内 `last == tail` 双重防环。

#### (3) `mb_split(head, at, &tail_out)`：两种切法 + 释放两步曲 + `COPYBREAK`
![mb_split 两种切法对比](notes_img/09_mb_split.png)
![mb_split 情形 B：48 KB 在 26 KB 处切开详细图解](notes_img/15_split_48kb_example.png)
![split 共享块释放两步曲与 COPYBREAK 解药](notes_img/16_split_free_and_copybreak.png)
- 强制 `0 < at < tot_len`（`at == 0` 绝不返回 `head`，防止双指针二次释放）。
- 找切点循环必须 **“先扣 `rem -= seg->len` → 记 `prev = seg` → 再跳 `seg = seg->next`”**，防无符号下溢！
- 情形 A（段边界）0 拷贝 0 共享；情形 B（块中间）调用 `mb_seg_dup_raw()` 让共享块 `ref++`。
- 释放时先释放一方只 `ref--`（另一方自动恢复 `ref==1` 可写），最后一方归零才整块回池；极端小尾巴长期霸占大块时用 **`COPYBREAK`** 解救。

#### (4) `mb_prepend(&pkt, n, &out_hdr)`：`mb_push` 失败时的零拷贝退路
![mb_prepend 零拷贝退路](notes_img/10_mb_prepend.png)
![mb_prepend 详细图解](notes_img/17_mb_prepend_detail.png)
- 二级指针 `mb_desc_t **pbuf` 直接切换新头段；数据靠块尾放置 `off = cap - n`，前面天然多出新 `Headroom`。
- **继承原头段 `MB_BF_DMA` 属性**，防止 STM32H7 等平台上新头段落进 DTCM 导致 TX DMA 报 `MB_E_NODMA`！

---

### 3.2 `src/mb_share.c`（T06）— 共享、切片与 COW ✅ `97 passed, 0 failed`

#### (1) `mb_clone`：浅克隆与重传时序（临时只读 vs 永久只读）
![mb_clone 与协议栈重传时序](notes_img/11_mb_clone_rtx.png)
- **`ref > 1`（临时只读）vs `MB_DF_VIEW_RO`（永久封条）**：重传副本传 `view_flags = 0`，发送完 `free(pkt)` 后 `ref` 降回 `1` **自动恢复可写**；传 `MB_DF_VIEW_RO` 则即使 `ref==1` 也永远只读。
- 每段标志公式：**`seg_flag = (uint8_t)((seg->flags & MB_DF_VIEW_RO) | (view_flags & MB_DF_VIEW_RO));`**（既继承原只读防洗白，又叠加本次请求）。

| 原 `seg` | 传入 `view_flags` | 结果 `seg_flag` | 语义 |
|---|---|---|---|
| 无 `VIEW_RO` | `0` | `0` | 临时共享只读（释放后恢复可写） |
| 无 `VIEW_RO` | `VIEW_RO` | `VIEW_RO` | 副本永久只读，原包不受影响 |
| 有 `VIEW_RO` | `0` | `VIEW_RO` | 继承只读，不准洗白 |
| 有 `VIEW_RO` | `VIEW_RO` | `VIEW_RO` | 永久只读 |

#### (2) `mb_slice`：跨段零拷贝子区间视图
![mb_slice 跨段零拷贝切片图解](notes_img/18_mb_slice_cross_seg.png)
- `take = min(rem, avail)` 只决定当前段拿多少；外层 `while (rem > 0 && seg != NULL)` 自动清 `skip=0`、继续拿下一段并串链，无论跨几段都 **0 字节复制**，失败全回滚。
- **刚切完当下不可写（`ref >= 2`）**，传 `view_flags` 的区别只在**之后**能否恢复可写（白名单只认 `0` 或 `MB_DF_VIEW_RO`，自动滤掉 `HEAD/DEV`）：
  - **姿势 A（零拷贝解封）**：切时传 `0`，等原包 `mb_free(buf)` 后 `ref` 降回 `1`，切片**自动恢复独占可写**（若传 `MB_DF_VIEW_RO` 则永久只读）。
  - **姿势 B（立刻改写）**：原包还要留着时，调 **`mb_make_writable(s)`** (COW) 拷出私有副本（并清掉 `VIEW_RO`），原包毫发无损。

#### (3) `mb_make_writable`：按需写时复制（COW）
![mb_make_writable 写时复制 COW](notes_img/12_mb_make_writable_cow.png)
![COW 真实发包场景图解](notes_img/19_cow_real_world_example.png)
- **两层省拷贝**：① 已独占可写的段直接跳过（0 拷贝）；② 共享段只 `memcpy` `seg->len` 有效字节（保留 `off`、继承 `MB_BF_DMA`）。
- **“换芯不换壳” + 单一释放出口**：原纸条 `seg` 地址和 `next` 不动，换上 `new_blk` 并清 `VIEW_RO`，再把 `old_blk` 塞进临时纸条 `tmp` 交给 `mb_free(tmp)`——零重复代码，未来 Phase 3 升级 `mb_free()` 支持外部内存时无需改动 `mb_share.c`！

---

### 3.3 `src/mb_access.c`（T07）— 跨段访问辅助 ✅ `65 passed, 0 failed`（6/6 已完成）

> **定位**：把跨段边界屏蔽在底层，热路径尽量保持 **0 拷贝**；必须连续时才按最小范围搬移，并严格遵守“**全有或全无** / **继承 `MB_BF_DMA`** / **失败不改 `*pbuf`**”三条铁律。

#### (1) `mb_header_ptr` 与 `mb_copy_out`（✅ 已完成）
![mb_header_ptr 双路径](notes_img/13_mb_header_ptr.png)
- **`mb_header_ptr(buf, off, len, scratch)`**：
  - **快路径**：逻辑区间 `[off, off + len)` 完整落在单个段内 → **0 拷贝直返内部指针**（此时 `scratch == NULL` 也能成功！）；
  - **慢路径**：跨段时直接复用 `mb_copy_out(buf, off, len, scratch) == len ? scratch : NULL`，消除重复的跨段拷贝循环。
- **`mb_copy_out(buf, off, len, dst)`**：先跳过整段定位 `(seg, skip)`，再按 `min(len, tot_len - off)` **自动截断**逐段 `memcpy`，返回实际读出的字节数。

#### (2) `mb_copy_in` 与 `static bool all_segs_isWritable()`（✅ 已完成）
![mb_copy_in 两阶段全有或全无跨段写入](notes_img/21_mb_copy_in_prepass.png)
- **严格越界检查**：和 `copy_out` 自动截断不同，`copy_in` 只要 `(uint32_t)off + (uint32_t)len > (uint32_t)buf->tot_len` 立即返回 `MB_E_RANGE`，**1 个字节也不改**。
- **两阶段“全有或全无”写入**：真正 `memcpy` 前先调 `static bool all_segs_isWritable(const mb_desc_t *buf, uint16_t off, uint16_t len)`，遍历本次碰到的**每一段**（跳过 `take == 0` 的空段），确认：
  - `blk != NULL`、`!(MB_BF_DEV_OWNED)`、`!(MB_DF_VIEW_RO | MB_BF_RO)`、`ref_or_next == 1`、`mb_data(seg) != NULL`。
  - 哪怕第 2 段共享/只读，第 1 段也**不会被改脏一半**！
- **设计权衡（`bool` vs `mb_err_t`）**：返回 `bool` 让 `mb_copy_in()` 预检调用极简洁，但会把 `MB_E_BUSY` / `MB_E_RO` / `MB_E_SHARED` 三种原因压成同一个 `false`（当前失败统一返 `MB_E_SHARED`）。日后调试 DMA/只读块若需精确区分，可改成返回 `mb_err_t` 或加输出参数 `mb_err_t *why`。

#### (3) 访问三兄弟对比：`mb_header_ptr` vs `mb_pullup` vs `mb_linearize`
![访问三兄弟对比：mb_header_ptr · mb_pullup · mb_linearize](notes_img/22_mb_pullup_vs_header_vs_linearize.png)

| API | 传参 | 前 `n` 字节已连续 | 跨段时 | 改链表吗 | 典型场景 |
|---|---|---|---|---|---|
| **`mb_header_ptr`** | `buf`（单指针 `const`） | 0 拷贝直返内部指针 | 拷进调用方栈 `scratch[]` | **不改** | 只读解析 ETH/IP/TCP 头 |
| **`mb_pullup`** | `&buf`（二级指针 `**`） | 0 拷贝直返 `mb_data(head)` | 拉前 `n` 字节进新头，**释放被抽空旧前缀**，尾链不动 | **可能换头**（`tot_len` 不变） | 对标 BSD/Linux `m_pullup` |
| **`mb_linearize`** | `&buf`（二级指针 `**`） | 单段可写且 `off >= headroom` → 0 拷贝 | 整包搬进 1 块连续新块（`next = NULL`），旧链全释放 | **可能换整链** | 老式无 SG 链表 DMA 发送 |

#### (4) `mb_pullup(&pbuf, n, &out_data)`：先检测，跨段才“拉上去”（✅ 已完成）
![mb_pullup 内部 4 步拆解](notes_img/23_mb_pullup_detail.png)
- **核心误区澄清**：“消费旧前缀” **≠** “丢失数据”！整包逻辑长度 `tot_len` 和所有字节完好无损；被释放的只是**字节已被搬进 `new_head` 的旧碎片纸条/块**（共享块仅安全 `ref--`）。正因头节点可能换成 `new_head`，所以必须传二级指针 `mb_desc_t **pbuf`。
- **快路径**：`head->len >= n` 时**零拷贝、零分配、零消费**，直接返回 `mb_data(head)`。
- **慢路径 4 步**：① 预扫前 `n` 字节（拦 `DEV_OWNED`、汇总 `MB_BF_DMA`）；② `mb_alloc(n, head->off, alloc_flags, &new_head)` + `mb_copy_out()`（失败原 `*pbuf` 不动）；③ 断开并 `mb_free(head)` 回收完整消费段，边界段只改描述符 `off += rem, len -= rem`（不碰 `blk`，共享也安全！）；④ 拼回尾链、`new_head->tot_len = orig_tot_len`，更新 `*pbuf` 与 `*out_data`。

**剥离算法逐帧拆解（`prev / seg / rem` 与 3 种收尾）**：
![mb_pullup 剥离算法逐帧图解](notes_img/24_pullup_trim_algo.png)
- **两个指针分工**：`prev` 永远指向**最后一个被“整段吃光”的节点**；`seg` 最终停在**第一个“没被整段吃光”的节点**（或 `NULL`）；`rem` 为还差多少字节凑够 `n`。
- **循环顺序铁律**：`while ((seg != NULL) && (rem >= seg->len))` 内**先扣 `rem -= seg->len`** → 记 `prev = seg` → 再跳 `seg = seg->next`。
- **3 种收尾全覆盖**：
  - **砍在段中间**（`0 < rem < seg->len`）：`seg` **不会被释放**！`prev->next = NULL` 剪在 `prev` 与 `seg` 之间，`mb_free(head)` 只会停在 `prev`；对 `seg` 仅前推纸条取景框（`off += rem, len -= rem`），不改 `blk`（即使 `ref == 2` 共享也安全）。被搬走的前 `rem` 字节留在原物理块里暂作“死区”（避免无意义的左移 `memcpy`），等整块 `mb_free()` 时一次性回池（与 `mb_split` 情形 B 同理）。
  - **正好砍在段边界**（`rem == 0, seg != NULL`）：`off += 0, len -= 0`，边界段原样保留，前面完整段全部断开释放。
  - **整条链全吃光**（`seg == NULL`）：跳过 `if (seg != NULL)` 防空指针，全部旧段释放，`new_head->next = NULL`。

#### (5) `mb_linearize` & `mb_compact_small`（✅ 已完成）
- **`mb_linearize(&pbuf, headroom)`（整包拍平的真相）**：在本架构下 **1 个 `desc` 只绑定 1 块 `blk`**，物理上分散的多块内存**不可能**零拷贝并归同一个 `desc`！所谓“拍平”其实是**重分配 1 块足够大的新块 + `mb_copy_out` 全量搬家 + `mb_free(old)`**，专门兜底不支持 Scatter-Gather 链表的老式外设 DMA。
  - 快路径：`old->next == NULL && mb_is_writable(old) && old->off >= headroom` 直接 0 拷贝返 `MB_OK`；
  - 慢路径：预扫整链拦截 `MB_BF_DEV_OWNED`（`MB_E_BUSY`），任意段带 `MB_BF_DMA` 即继承 `MB_ALLOC_DMA`。
- **`mb_compact_small(&pbuf, threshold)`（`COPYBREAK`）**：
  - **为什么 `old->tot_len >= threshold` 返 `MB_OK` 而不是 `MB_E_INVAL`？**
    - `threshold` 是**“小包判定门槛”**（优化提示），不是压缩目标上限！调用方在收包路径无脑调用 `mb_compact_small(&pkt, 256u)`，大包（如 572B）完全合法，只是不值得搬家；若返 `MB_E_INVAL` 会误触发 `on_error` 回调与 `err_cnt`。
  - **为什么不需要在 `g_core` 额外缓存全局最小池？**
    - `core->pools[0]` 因升序约束天然就是全局最小池，0 额外字段开销；
    - 仅看全局最小池会漏掉 3 种真实情况：① `old->off`（`headroom`）占空间（`need = tot_len + off`）；② `MB_BF_DMA` 属性筛选（如 `pool0=32B NORM`、`pool1=128B DMA` 时 20B DMA 包必须留在 `pool1`！）；③ 多级池中间档（如 `120B` 从 `1536B` 缩到 `256B`）或小池临时已空。
  - **零冗余快路径**：先累加 `old_total_cap`，顺手扫 `core->pools[]` 看是否存在**严格更小 + 装得下 `need` + 满足 DMA** 的档位；不存在则 **0 分配直接返 `MB_OK`**；存在才调用 `mb_alloc()`（尽力而为，小池空或未变小就原地保留旧包返 `MB_OK`）。

---

### 3.4 `tests/test_m2_diff.c` — 平坦数组 Oracle 随机差分压测 ✅ `50,007 passed, 0 failed`

![Phase 2 平坦数组差分测试](notes_img/14_diff_testing.png)
![MiniBuf Phase 2 压轴差分测试仪表盘](notes_img/25_diff_test_dashboard.png)

> **可交互回放看板**：浏览器打开 [diff_dashboard.html](diff_dashboard.html)，支持播放/暂停、调速、拖动时间轴、点击折线跳转，实时观察 4 级池块格、`reserve` 水位线、16 个并发槽位段数与共享 `ref`。

- **测试夹具**：`32B×32 (NORM, r=2)` · `64B×24 (NORM, r=2)` · `128B×16 (DMA, r=1)` · `256B×12 (DMA, r=1)` · `128 张 desc` · `16 个并发槽位` · 固定种子 `0x4D425546`。
- **5 条每步全量不变量**：① `HEAD`/状态魔数/无环/`off+len <= cap`；② `tot_len == Σ seg->len == oracle.len`；③ `mb_copy_out` 与平坦数组 Oracle **逐字节相等**；④ 遍历所有存活槽位反推每块引用数 **严格等于 `ctrl[].ref_or_next`**；⑤ `live_descs + desc_pool.free_cnt == 128`。
- **极限战报**：
  - 最大链表深度 **`30` 段**，单块最高并发共享 **`ref = 10`**；
  - `POOL 0/1` 严守 `reserve = 2`（`min_free = 2`）；`POOL 2/3` 与 `desc` 压到 `min_free = 0` 仍零崩溃、零泄漏，收官全部 **100% 归仓**！
- **诚实备注**：`mb_put / mb_trim` 按 M1 文档声明的“单段语义”测试（仅 `next == NULL` 时调用）；`reserve` 因随机 `alloc` 多为 `sz > 0` 而大多跳过（如需重点压测可将部分 `alloc` 设为 `sz = 0`）。

---

## 4. Phase 1 + Phase 2 API 速查总表

| 模块 | API | 所有权 | 是否拷 Payload | 进临界区 | 继承 `MB_BF_DMA` |
|---|---|---|---|---|---|
| `mb_buf` | `mb_alloc` | `[out]` 返回新头 | 否 | **是（唯三之一）** | 按 `alloc_flags` |
| `mb_buf` | `mb_free` | `[consume]` 必消费 | 否 | **是（每段一次）** | — |
| `mb_buf` | `mb_seg_dup_raw` | `[out]` 共享分身 | 否 | **是（唯三之一）** | 同原 `blk` |
| `mb_buf` | `mb_push / pull / put / trim / reserve` | `[modify]` 原地改视图 | 否 | 否（扩必查可写） | — |
| `mb_buf` | `mb_is_writable / headroom / tailroom` | `[borrow]` 只读查询 | 否 | 否（无锁判据） | — |
| `mb_chain` | `mb_alloc_chain` | `[out]` 事务分配 | 否 | 复用 `mb_alloc` | 按 `alloc_flags` |
| `mb_chain` | `mb_cat(head, tail)` | `[consume tail]` 仅 `OK` 时 | 否 | 否 | — |
| `mb_chain` | `mb_split(head, at, &tail)` | `[out tail]` | 否（中段 `ref++`） | 复用 `dup_raw` | 同原 `blk` |
| `mb_chain` | `mb_prepend(&pbuf, n, &hdr)` | `[replace head]` | 否 | 复用 `mb_alloc` | **是** |
| `mb_share` | `mb_ref_count` | `[borrow]` | 否 | 否 | — |
| `mb_share` | `mb_clone / mb_slice` | `[out]` 共享视图 | 否 | 复用 `dup_raw` | 同原 `blk` |
| `mb_share` | `mb_make_writable` | `[modify]` COW | 仅共享段有效字节 | 复用 `alloc/free` | **是** |
| `mb_access` | `mb_header_ptr` | `[borrow]` | 单段 **0** / 跨段 `scratch` | 否 | — |
| `mb_access` | `mb_copy_out` | `[borrow]` | 是（尾部自动截断） | 否 | — |
| `mb_access` | `mb_copy_in` | `[modify]` | 是（先 `all_segs_isWritable`） | 否 | — |
| `mb_access` | `mb_pullup(&pbuf, n, &dp)` | `[replace head]` | 首段够 **0** / 跨段拉前 `n` | 复用 `alloc/free` | **是** |
| `mb_access` | `mb_linearize(&pbuf, hr)` | `[replace chain]` | 单段够 **0** / 否则全量搬家 | 复用 `alloc/free` | **是** |
| `mb_access` | `mb_compact_small(&pbuf, thr)` | `[replace chain]` | `< thr` 且有更小档才搬 | 复用 `alloc/free` | **是** |

---

## 5. 端到端视角：一个数据包的一生

![一个数据包的一生：端到端零拷贝全链路](notes_img/20_packet_lifecycle_end2end.png)

---

## 6. Phase 3 进展（`mb_port` · `mb_ext` · `mb_diag`）

> Phase 3 要解决的 3 个现实工程问题：**外部内存接入与 ISR 延迟回收（T09 ✅）**、**真多线程与中断并发压测（T08 ✅）**、**在线诊断与泄漏定位（T10 ✅ 3/3）**。

1. **`mb_port.h` 移植极简（< 20 行）**：
   - 全库只有 `mb_buf.c` 的 **3 个函数**（`mb_alloc / mb_free / mb_seg_dup_raw`）进微临界区，无嵌套锁、零死锁风险。
   - 移植只需：`MB_CRIT_ENTER/EXIT`（MCU 用 `PRIMASK`/`BASEPRI`，**别用 Mutex**，因为 ISR 会调用 `mb_free`！）+ `MB_IN_ISR()` + 可选 `svc_notify`。
   - 宿主测试支持 `-DMB_HOST_SIM_ISR` 动态切换模拟中断上下文（生产构建仍为零开销 `(0)`）。

2. **`mb_ext.c`（T09）— 外部内存与 ISR 延迟回收 ✅ `33 passed, 0 failed`（6/6 全部完成）**：
   ![Phase 3 (T09)：mb_ext 外部内存接入与 ISR 侵入式延迟回收](notes_img/28_mb_ext_deferred_reclaim.png)
   - **类比 lwIP `PBUF_ROM / PBUF_CUSTOM`**：`mb_ext_t` 住在内部 RAM，`hdr` 位于**偏移 0**（静态断言锁定），`desc->blk` 统一指向 `&ext->hdr`。
   - **为什么 `mb_push / put / reserve / headroom / tailroom` 一行不用改？** 因为它们统一走 `mb_blk_base()` 与 `mb_blk_cap()`，这两处按 `src_id == MB_SRC_EXT` 直接读 `ext->base / ext->cap`；外部 `cap` 是物理总容量，`off / len` 是初始有效区间（天然拥有 `headroom = off`、`tailroom = cap - off - len`）。
   - **无自动链式分配**：MiniBuf 不分配外部内存，每块外部内存单独 `mb_attach_ext()`，需要混拼（如 `[RAM 协议头] + [Flash 常量正文]`）时手动 `mb_cat()` 即可，释放时整条链一次 `mb_free(head)` 各自按归属回收。
   - **`bflags` 白名单过滤**：`& (RO | DMA | CACHED | DEV_OWNED | FREE_ISR_SAFE)` **保留** 5 个用户属性、强清内部生命周期位 `FREE / RECLAIM_PENDING`、再 `|= MB_BF_EXT`。
   - **`mb_free()` 三路分流 vs `mb_service(max_items)` 分工**：
     - “直调还是挂队”写在 **`mb_free()`** 中：`free_fn == NULL` 直接还 `ext`；任务上下文或带 `FREE_ISR_SAFE` 时临界区内拷出参数还 `ext`、临界区外直调；ISR 且非 ISR 安全时置 `RECLAIM_PENDING`、经 `ext->link` 头插 `reclaim_head`（**永不满、绝不丢回收**）、出临界区调 `svc_notify()`。
     - **`mb_service(max_items)`** 不是内部线程，而是由主循环/低优先级任务调用的排空函数（ISR 误调直返 `0`）：`max_items == 0` 全排空，`> 0` 按单次预算分批回收（防慢回调卡死任务/喂狗）；临界区内摘链归还 `ext`、临界区外执行 `free_fn()`（防重入死锁）。
   - **封装细节**：通过内部访问器 `mb_core_get_mut()` 让 `mb_ext.c` 安全访问 `g_core`，避免把 `g_core` 暴露为全局变量。

3. **`test_m3_mt.c`（T08）— 真多线程 + 模拟 ISR 并发压测 ✅ `17 passed, 0 failed`**：
   - 宿主启用 `-pthread -DMB_HOST_PTHREAD -DMB_HOST_SIM_ISR`（`mb_buf.c` 仅 3 处微临界区切到 `pthread_mutex_t`；`__thread t_in_isr` 让模拟 ISR 线程与工作线程真正并发）。
   - **6 线程压测战报**：总操作 **`63,560`** 次；`ext_alloc = ext_free = svc_drained = notify = 7,958`（严格 1:1:1:1 守恒！）；`EXT` 池打到 `min = 0` 仍 **0 崩溃、0 损坏、0 ISR 违规回调、0 泄漏**，全部 100% 归仓。

4. **`mb_diag.c`（T10）— 在线诊断、统计与回调设计**：
   - **`mb_stats(out)`（✅ 已完成）**：整段读包进单次短临界区防止撕裂快照，直写 `*out` 省掉栈副本；`reclaim_head` 遍历带 `pending <= ext_pool.count` 防死循环护栏。
   - **`mb_check(report)`（✅ 已完成）**：仅限任务上下文（ISR 返 `MB_E_CONTEXT`），零 `malloc` 全量审计 **I1–I7**（描述符/块/ext 空闲链、`off + len <= cap`、`tot_len == Σ len`、`ref_or_next` 精确对账、`reclaim_head` 状态与标志一致性）。
     - **4 大实战场景**：开发/压测低频巡检、故障现场取证、单测/启停门禁、量产版串口 Shell 手动诊断（不在热路径死循环跑！）。
   - **`mb_dump_leaks(cb, ctx)`（✅ 已完成）**：遍历整张 `desc_pool.storage[]` 数组找出所有在用 `HEAD` 链（退出临界区后再调回调，避免慢速串口输出拖长关中断）；异常 `d->blk == NULL` 时填入 `MB_SRC_INVALID (0xFD)`，与 `MB_SRC_EXT (0xFF)` 明确区分。
   - **主动 vs 被动回调黄金法则**：
     - 调用方**主动查询**（`mb_stats / mb_check / mb_dump_leaks`）→ 直接填输出结构体 / 调用时临时传 `(cb, ctx)`（0 常驻 RAM、多线程安全、不绑定 `printf`）；
     - 库内部**被动事件**（`on_error / svc_notify`）→ 在 `mb_init_cfg_t` 中一次性静态注册。

---

## 7. 高频避坑与全局铁律速查表

| # | 铁律 / 避坑点 | 原因 |
|---|---|---|
| 1 | `==` 优先级高于 `&`，**必须加内层括号** | `((x & FLAG) == 0u)`，否则恒算 `x & 0` 校验失效 |
| 2 | `MB_STATE_*` 是互斥魔数，**用 `!=` 不用 `&`** | `0x96 & 0x5A != 0` 会误放行 `DEV` 状态 |
| 3 | 指针范围与对齐校验一律用 **`uintptr_t`** | 避免对无关/野指针做比较或减法触发 C 未定义行为 |
| 4 | 长度/偏移加法先转 **`uint32_t`**；乘法先转 **`size_t`** | 防 `uint16_t` 溢出回绕（`60000+10000=4464`） |
| 5 | 反向地址查找先拦 **`blk_size == 0`**；池块数 **`< MB_FREE_END`** | 防除零；防块数撞上 `0xFFFF` 链尾哨兵 |
| 6 | 跨段遍历切点：**先 `rem -= seg->len`，再跳 `seg = seg->next`** | 先跳后减会减到下一段长度造成无符号下溢 |
| 7 | 链循环条件写 **`while (seg != NULL)`** 而非 `seg->next != NULL` | 避免漏掉尾段，单段包直接空指针崩溃 |
| 8 | 派生新块一律**继承 `MB_BF_DMA`** | 防新头段/COW 副本误落 DTCM 导致 TX DMA 失败 |
| 9 | 释放尽量走**单一出口 `mb_free()`** | 自动复用微临界区、错误上报与未来外部内存回收 |
| 10 | 失败时**原样 `return err`**，输出指针先清 `NULL` | 不吞掉 `MB_E_NODESC` 等真实错误码，不留野值 |
| 11 | 跨段写操作先做**全段可写预检**，全过才 `memcpy` | 防止后段共享/只读/DMA 占用导致前段被改脏一半 |
| 12 | 优化提示型 API 无事可做时返 **`MB_OK`** | `MB_E_INVAL` 专用于真实 Bug/非法参数，不污染错误计数与钩子 |

---

## 8. 全项目进度总表

| 阶段 | 模块 / 任务 | 状态 | 测试 |
|---|---|---|---|
| **Phase 1** | `mb_pool.c` (T02) — 带外固定块池 | ✅ 已完成 | `74 / 74` |
| **Phase 1** | `mb_desc.c` (T04) — 侵入式描述符池 | ✅ 已完成 | `43 / 43` |
| **Phase 1** | `mb_buf.c` (T03/T04) — 总控台与单段视图 API | ✅ 已完成 | `82 / 82` |
| **Phase 2** | `mb_chain.c` (T05) — `alloc_chain / cat / split / prepend / append` | ✅ 已完成 | `250 / 250` |
| **Phase 2** | `mb_share.c` (T06) — `ref_count / clone / slice / make_writable`（事务式 COW） | ✅ 已完成 | `236 / 236` |
| **Phase 2** | `mb_access.c` (T07) — `header_ptr / copy / pullup / linearize / compact` | ✅ 已完成（6/6） | `65 / 65` |
| **Phase 2** | `test_m2_diff.c` — 平坦数组 Oracle 随机差分压测（50,000 步，含多段 `mb_put`） | ✅ 已完成 | `50,007 / 50,007` |
| **Phase 3** | `mb_ext.c` (T09) — 外部内存与 ISR 延迟回收 | ✅ 已完成（6/6） | `33 / 33` |
| **Phase 3** | `test_m3_mt.c` (T08) — 6 线程 + 模拟 ISR 并发压测 + 锁外 `on_error` 验重入 | ✅ 已完成 | `25 / 25` |
| **Phase 3** | `mb_diag.c` (T10) — `stats / check / dump_leaks` | ✅ 已完成（3/3） | `25 / 25` |
| **MVP** | `test_m3_e2e.c` (T12) — 端到端零拷贝 RX/TX 集成演示 | ✅ 已完成 | `54 / 54` |
| **Easy** | `mb_easy.c` / `mb_pools_def.h` — X-Macro 一行启动（6 列 `mem_attr`） | ✅ 已完成 | `13 / 13` |
| **MCU DX** | `minibuf.h` · `MB_DMA_CACHE_LINE` · `ports/host/mb_port.h` · `mb_port_template.h` | ✅ 已完成 | `10 / 10` |
| **Ports** | `ports/{host,baremetal,freertos,rtthread}/mb_port.h` 移植模板 | ✅ 已就绪 | — |

> **🎉 MiniBuf 全量通关！11 套测试 + 3 个示例全绿累计：`50,917 passed, 0 failed` · `gcc -std=c99 -Wall -Wextra` 0 错误 0 警告 · 全仓代码标准英文注释**

---

## 9. 常用构建与测试命令

```powershell
# 在 E:\minibuf 下执行
.\build.ps1 1       # 只跑 Phase 1 Step 1 (mb_pool)
.\build.ps1 2       # 只跑 Phase 1 Step 2 (mb_desc)
.\build.ps1 3       # 只跑 Phase 1 Step 3 (mb_buf)
.\build.ps1 chain   # 只跑 Phase 2 Step 1 (mb_chain)
.\build.ps1 share   # 只跑 Phase 2 Step 2 (mb_share)
.\build.ps1 access  # 只跑 Phase 2 Step 3 (mb_access，65/65)
.\build.ps1 diff    # 只跑 Phase 2 压轴差分压测 + 输出 build/diff_trace.json
.\build.ps1 ext     # 只跑 Phase 3 Step 1 (mb_ext，带模拟 ISR，33/33)
.\build.ps1 mt      # 只跑 Phase 3 Step 2 (T08，6 线程 + 模拟 ISR，25/25)
.\build.ps1 diag    # 只跑 Phase 3 Step 3 (T10，mb_diag，25/25)
.\build.ps1 e2e     # 只跑 MVP 端到端零拷贝 RX/TX 集成演示 (T12，54/54)
.\build.ps1 easy    # 只跑 X-Macro 一行启动测试 (mb_easy，13/13)
.\build.ps1 dma     # 只跑 DMA Cache 行对齐 + minibuf.h 测试 (MB_DMA_CACHE_LINE=32，10/10)
.\build.ps1 all     # 一键全跑 11 套测试 + 3 个独立示例（50,917/50,917）
.\build.ps1         # 全跑 Phase 1 + Phase 2（50,757/50,757）
```

---

## 10. MCU 易用性优化与多内存域取舍记录

### 10.1 已落地优化（Commit `e3d71d4`）

- **统一总入口头文件 `include/minibuf.h`**：一把导出全部公共模块（含 `mb_easy.h`），日常接入只需 `#include "minibuf.h"` + `MB_INIT_DEFAULT()`。
- **DMA Cache 行对齐校验 `MB_DMA_CACHE_LINE`**：在 `include/mb_cfg.h` 新增编译期宏（默认 `0u`，Cortex-M7 等带 D-Cache 平台传 `-DMB_DMA_CACHE_LINE=32`）。`src/mb_pool.c` 做了 2 的幂静态断言，并在 `mb_pool_init()` 与 `mb_diag.c` 的 `mb_check()`（`invariant_id = 1u`, `"dma_pool_unaligned"`）中校验每个 `MB_POOL_ATTR_DMA` 池的 `base` 与 `blk_size` 均对齐，防止相邻 DMA 块共用同一条 Cache 行。
- **修复 `mb_port.h` 同目录优先搜索陷阱**：将宿主桩移至 `ports/host/mb_port.h` 并删除原 `include/mb_port.h`，同步在 `CMakeLists.txt` 增加 `MB_PORT_DIR`（默认 `ports/host`）。切平台只需改 `-Iports/<平台> -Iinclude`，且真机漏配移植层会在编译期直接报错，不会静默编入空临界区。

### 10.2 已演进解决：`MB_POOL_LIST(X)` 第 6 列 `mem_attr` 按池分段

原 `include/mb_pools_def.h` 中所有池共用同一个 `MB_MEM_ATTR_POOL_MEM` 宏，导致在多内存域 MCU（STM32F407 CCMRAM + SRAM、STM32H7 DTCM + D2 SRAM）上使用 `mb_init_default()` 时无法按池分放物理内存段。

- **已落地改造（Commit `67b6232`）**：为 `MB_POOL_LIST(X)` 增加第 6 列 `mem_attr`（默认保持 `MB_MEM_ATTR_POOL_MEM`，单 SRAM 芯片无感）；多 RAM 芯片只需用单标识符宏包住 `__attribute__((section("..."), aligned(...)))` 并匹配链接脚本段名（`.ld` / `.sct`），即可在 `mb_init_default()` 中直接实现不同池落入不同物理 RAM（已用 `arm-none-eabi-objdump -h` 验证 `.test_ccm` 与 `.test_dma` 独立分段与对齐）。
- **核心认知**：`MB_POOL_ATTR_DMA` 是逻辑运行期能力标签（负责选档过滤、派生继承与 Cache 行对齐校验）；真正的物理地址永远由「链接脚本 + `section` 属性」决定。
- **编译器对齐语法备忘**：GCC / Clang / Keil AC6 均支持 `__attribute__((aligned(32)))`；仅老版本 Keil AC5 或 IAR 需要额外适配 `__align(32)` / `#pragma data_alignment=32`。

### 10.3 核心鲁棒性与 API 精修（多段 `mb_put` / 锁外 `on_error` / 同步读 `ref` / `alloc_flags`）

在完成 Codex 并发与事务式 COW 合入及 STM32F401RCT6 真机 84 MHz 冒烟验证后，对核心层完成了五项精细打磨：

1. **多段链 `mb_put()` + 单段 `mb_reserve()` 边界**（`include/mb_buf.h`、`src/mb_buf.c`）：
   - `mb_put()` 沿 `next` 走到链尾 `last`，仅校验 `last` 的可写性与 `tailroom` 并同步更新 `last->len` 与 `buf->tot_len`（前段只读/共享、尾段可写的混链也可安全扩展）；并放开了 `test_m2_diff.c` 中的多段 `OP_PUT` 进入 50,000 步随机差分验证。
   - `mb_reserve()` 补齐 `buf->next != NULL` 与 `MB_STATE_OWNED` 校验，严格限定为空单段视图。
2. **`mb_report_err()` 与 `mb_free()` 锁外执行 `on_error`**（`src/mb_buf.c`）：
   - `mb_report_err()` 在极短临界区内原子更新 `err_cnt / last_err` 并拷贝 `on_error`，出锁后再触发回调；
   - `mb_free()` 内层 `mb_free_ref0 / mb_free_ext_ref0` 不再持锁调用 `on_error`，同样延迟到 `MB_CRIT_EXIT` 后执行（与 `ext_fn`、`svc_notify` 保持一致）。`test_m3_mt.c` 在非递归 `pthread_mutex_t` 下通过回调内反调 `mb_alloc/mb_free` 验证零死锁。
3. **跨线程 `ref` 读取同步与防嵌套死锁**（`src/mb_buf.c`、`src/mb_share.c`、`src/mb_access.c`、`src/mb_diag.c`）：
   - `mb_check_writable()` 与 `mb_ref_count()` 在短临界区内读取 `blk->bflags` 和 `blk->ref_or_next`，消除跨线程共享块读写竞争；
   - `mb_access.c` 的 `all_segs_isWritable()` 改为复用 `mb_is_writable()`；
   - `mb_diag.c` 的 `mb_check()` 已持外层临界区，改为内联检查标志位，避免在非递归锁下发生嵌套死锁。
4. **`mb_prepend()` / `mb_append()` 统一增加 `uint8_t alloc_flags` 参数**（`include/mb_chain.h`、`src/mb_chain.c`）：
   - 与 `mb_alloc()` / `mb_alloc_chain()` 风格统一，白名单透传 `MB_ALLOC_FALLBACK_UP | MB_ALLOC_PRIO_CRITICAL | MB_ALLOC_DMA`，并始终自动叠加继承自邻接块的 `MB_ALLOC_DMA`。调用方可自主决定小池耗尽时是严格拒配（`MB_ALLOC_NONE`）还是允许升档（`MB_ALLOC_FALLBACK_UP`）。
5. **一键全量脚本 `.\build.ps1 all`**：一条命令连续跑完全部 11 套测试 + 3 个独立示例（`50,917 passed, 0 failed`）。

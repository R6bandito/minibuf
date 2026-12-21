# MiniBuf 架构总览与学习笔记

> 从 **Phase 1** 到 **Phase 2** 系统梳理版，全部配图位于 `docs/notes_img/`（共 **21 张高清 PNG**）。完整原始设计见 [MiniBuf_架构设计_v0.1.md](MiniBuf_架构设计_v0.1.md)。

---

## 目录

1. [全局鸟瞰（30 秒看懂 MiniBuf）](#1-全局鸟瞰30-秒看懂-minibuf)
2. [Phase 1：底座三件套（`mb_pool` · `mb_desc` · `mb_buf`）](#2-phase-1底座三件套mb_pool--mb_desc--mb_buf)
3. [Phase 2：完整核心引擎（`mb_chain` · `mb_share` · `mb_access`）](#3-phase-2完整核心引擎mb_chain--mb_share--mb_access)
4. [端到端视角：一个数据包的一生](#4-端到端视角一个数据包的一生)
5. [高频避坑与全局铁律速查表](#5-高频避坑与全局铁律速查表)
6. [全项目进度总表](#6-全项目进度总表)
7. [常用构建与测试命令](#7-常用构建与测试命令)

---

## 1. 全局鸟瞰（30 秒看懂 MiniBuf）

> **一句话定位：“纸条独占、货箱共享、账本带外、静态零 `malloc`。”**

夹在 `外设驱动 / DMA / ISR ↔ 网络协议栈 ↔ 应用任务` 之间的轻量级 C99 数据容器，核心目标：
- 不动数据只挪偏移 → **零拷贝加/剥协议头**
- 跨任务只传 `mb_desc_t*` 指针 → **零拷贝流转**
- 编译期静态多级固定块池 → **O(1) 分配与回收、无碎片、可预测**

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

#### (3) `mb_make_writable`：按需写时复制（COW）
![mb_make_writable 写时复制 COW](notes_img/12_mb_make_writable_cow.png)
![COW 真实发包场景图解](notes_img/19_cow_real_world_example.png)
- **两层省拷贝**：① 已独占可写的段直接跳过（0 拷贝）；② 共享段只 `memcpy` `seg->len` 有效字节（保留 `off`、继承 `MB_BF_DMA`）。
- **“换芯不换壳” + 单一释放出口**：原纸条 `seg` 地址和 `next` 不动，换上 `new_blk` 并清 `VIEW_RO`，再把 `old_blk` 塞进临时纸条 `tmp` 交给 `mb_free(tmp)`——零重复代码，未来 Phase 3 升级 `mb_free()` 支持外部内存时无需改动 `mb_share.c`！

---

### 3.3 `src/mb_access.c`（T07）— 跨段访问辅助（下一步 ⏳）

![mb_header_ptr 双路径](notes_img/13_mb_header_ptr.png)
- **`mb_header_ptr(buf, off, len, scratch)`**：段内连续直返内部裸指针（0 拷贝），跨段才拼进 `scratch[]`。
- **`mb_copy_in / mb_copy_out`**：按逻辑偏移跨段读写（`copy_in` 逐段查可写）。
- **`mb_pullup(buf, n)`**：保证前 `n` 字节在首段连续。
- **`mb_linearize(&buf, headroom)`**：压平为单段连续块（对接无 SG 能力的 DMA，继承 `DMA` 属性）。
- **`mb_compact_small(buf, threshold)`**：`COPYBREAK` 把长期留存的小包迁到小规格池。

**Phase 2 验收杀手锏：平坦数组差分测试**
![Phase 2 平坦数组差分测试](notes_img/14_diff_testing.png)

---

## 4. 端到端视角：一个数据包的一生

![一个数据包的一生：端到端零拷贝全链路](notes_img/20_packet_lifecycle_end2end.png)

---

## 5. 高频避坑与全局铁律速查表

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

---

## 6. 全项目进度总表

| 阶段 | 模块 / 任务 | 状态 | 测试 |
|---|---|---|---|
| **Phase 1** | `mb_pool.c` (T02) — 带外固定块池 | ✅ 已完成 | `74 / 74` |
| **Phase 1** | `mb_desc.c` (T04) — 侵入式描述符池 | ✅ 已完成 | `43 / 43` |
| **Phase 1** | `mb_buf.c` (T03/T04) — 总控台与单段视图 API | ✅ 已完成 | `82 / 82` |
| **Phase 2** | `mb_chain.c` (T05) — `alloc_chain / cat / split / prepend` | ✅ 已完成 | `106 / 106` |
| **Phase 2** | `mb_share.c` (T06) — `ref_count / clone / slice / make_writable` | ✅ 已完成 | `97 / 97` |
| **Phase 2** | `mb_access.c` (T07) — `header_ptr / copy / pullup / linearize / compact` | ⏳ 下一步 | — |
| **Phase 2** | `test_m2_diff.c` — 平坦数组 Oracle 随机差分压测 | ⏳ 待开始 | — |
| **Phase 3** | `mb_ext / mb_svc / mb_port` (T08/T09/T10) — 外部 DMA · 延迟回收 · 多线程 | 📋 规划中 | — |

> **当前累计：`402 passed, 0 failed` · `gcc -std=c99 -Wall -Wextra` 0 错误 0 警告 · 全仓代码标准英文注释**

---

## 7. 常用构建与测试命令

```powershell
# 在 E:\minibuf 下执行
.\build.ps1 1       # 只跑 Phase 1 Step 1 (mb_pool)
.\build.ps1 2       # 只跑 Phase 1 Step 2 (mb_desc)
.\build.ps1 3       # 只跑 Phase 1 Step 3 (mb_buf)
.\build.ps1 chain   # 只跑 Phase 2 Step 1 (mb_chain)
.\build.ps1 share   # 只跑 Phase 2 Step 2 (mb_share)
.\build.ps1         # 全跑（M1 + mb_chain + mb_share，当前 402/402）
```

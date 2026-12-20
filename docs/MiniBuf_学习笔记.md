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

---

## 5. 里程碑 1 进度清单

### Step 1：`src/mb_pool.c`（带外固定块池）✅ `74 passed, 0 failed`
- [x] **1.1** `mb_pool_init`（参数校验、映射静态属性、串空闲链 `0→1→…→0xFFFF`、初始化 `rt`）
- [x] **1.2** `mb_pool_alloc_blk`（保留水位检查 + O(1) 弹链头 + 更新 `min_free`）
- [x] **1.3** `mb_pool_free_blk`（范围校验 + 二次释放检测 + LIFO 头插回收）
- [x] **1.4** `mb_pool_blk_index`（控制头指针 → 块索引）
- [x] **1.5** `mb_pool_blk_base`（控制头指针 → Payload 起始地址）
- [x] **1.6** `mb_pool_hdr_from_addr`（带偏移地址 → 控制头指针）

### Step 2：`src/mb_desc.c`（描述符池）
- [ ] **2.1–2.4** `init / is_valid_ptr / pop / push`

### Step 3：`src/mb_buf.c`（核心视图 API）
- [ ] **3.1–3.13** `is_writable / alloc / free / data / len / tot_len / headroom / tailroom / push / pull / put / trim / reserve`

---

## 6. 常用命令

```powershell
# 在 E:\minibuf 下执行
.\build.ps1 1   # 只跑 Step 1 (mb_pool)
.\build.ps1 2   # 只跑 Step 2 (mb_desc)
.\build.ps1 3   # 只跑 Step 3 (mb_buf)
.\build.ps1     # 全跑
```

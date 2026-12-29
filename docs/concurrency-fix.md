# MiniBuf 并发修复说明

本地分支 `fix/minibuf-pool-race` 基于 `721c059eac528a0b6d7359830ed53e3f3a5d33f8`。改动限于两处已复现的数据竞争、相关回归检查和说明。没有改动 main 或推送远端。

## 修了什么

- **库的空闲块计数**　`src/mb_chain.c` 的 `find_max_avail_blk_size` 原先在锁外读 `free_cnt`，其他线程可同时借还块。现在选档扫描和写方使用同一套端口临界区。只保护单次扫描，默认最多 8 档。调用 `mb_alloc`、释放或回滚前已经退出，不嵌套获取锁。单块成功路径不增加临界区。
- **测试的结束标志**　`tests/test_m3_mt.c` 用已有的 `g_stat_mtx` 同步读写 `g_isr_done`，去掉 `volatile`。先调用 `mb_service`，再持锁更新计数并检查结束标志。主线程在 join 后排空剩余项。
- **回归检查**　两个工作线程都必须成功分配过大于最大档的多段包，且回收通知数须非零并等于最终排空数。断言检查路径和结果，竞争由 ThreadSanitizer（TSan）检测。

选档只取得快照。之后若其他任务先取走块，实际分配仍可能失败，原有重新检查与回滚逻辑保留。同一条链仍要求单一所有者。多段 `put/trim` 语义和逐段 COW 失败行为未改。

## 验证结果

Linux x86_64，GCC 14.2.0，CMake 3.31.10。常规 11 套共 50,628 项通过，0 失败。另跑 30 轮六线程测试及 5 轮 CMake TSan 构建的六线程测试，均为 19 项通过，TSan 未报竞争。

| 单独用 GCC C99 + TSan 交叉复测 | 本次告警 | 退出码 |
|---|---|---:|
| 旧库 + 旧测试 | 池计数 13 条，结束标志 1 条 | 66 |
| 旧库 + 新测试 | 仅池计数 13 条 | 66 |
| 新库 + 旧测试 | 仅结束标志 1 条 | 66 |
| 新库 + 新测试 | 无 | 0 |

告警条数会随调度变化。裸机、FreeRTOS 和 RT-Thread 使用仓库端口头与宿主模拟原语验证了任务及中断分支、多段分配和耗尽回滚，未出现嵌套或掩码恢复异常。未验证目标板、实际 RTOS、中断延迟、DMA 或 Windows PowerShell 构建。结果仅覆盖本次测试路径。

## 在 Linux 仓库根目录复测

```bash
cmake -S . -B build-tsan -DCMAKE_C_FLAGS="-O1 -g -fsanitize=thread -pthread" \
  -DCMAKE_EXE_LINKER_FLAGS="-no-pie"
cmake --build build-tsan --target test_m3_mt
./build-tsan/test_m3_mt
```

检查进程退出码和 TSan 输出。旧版即使打印 17 项全部通过，仍会因检测到竞争而退出 66。

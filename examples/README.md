# MiniBuf · 三个可独立运行的小程序

在仓库根目录执行。每个程序各有一个 `main`，各初始化一次默认实例。运行成功返回 0，退出前在无并发操作时检查不变量和残留链。

## 1. 裸机主循环 · `examples/baremetal.c`

```sh
gcc -std=c99 -Wall -Wextra -Iports/host -Iinclude src/*.c examples/baremetal.c -o baremetal
./baremetal
```

预期输出 `Sensor 1: 235 tenths of a degree`，即 23.5 °C。编入 `src/mb_easy.c` 后，`MB_INIT_DEFAULT()` 使用 `include/mb_pools_def.h` 的 `MB_POOL_LIST(X)`。改容量只需在该表按块大小升序填写名称、块大小、数量、保留数和属性，再全量重编译。

申请 3 字节并预留 4 字节头部空间。`mb_copy_in/out` 都复制数据，故释放后仍可使用本地输出数组。分配失败时没有缓冲区要释放，读写失败则由当前所有者清理。

## 2. 两个任务交接 · `examples/rtos_queue.c`

```sh
gcc -std=c99 -Wall -Wextra -Iports/host -Iinclude -DMB_HOST_PTHREAD -pthread src/*.c examples/rtos_queue.c -o rtos_queue
./rtos_queue
```

预期输出 `Queued 99, verified 99, dropped 1`。主线程发送，另一线程接收。先放入 0，队满时主动丢弃 1 并释放。接收线程启动后，2 到 99 等待空位，接收端检查顺序和校验字节后释放。这里的等待仅用于任务上下文。

队列锁保护槽位并发布已写好的数据，MiniBuf 的端口锁保护内部元数据。所有编译单元都要启用 `MB_HOST_PTHREAD`。队列只复制指针，发送成功后发送者不得再使用描述符或载荷指针。该例每包独占，未处理不同线程共享同一块时引用查询和增减的同步缺口。

**换成 FreeRTOS** 时，用 `queue.h` 的队列替换 pthread 代码。队列项大小为 `sizeof(mb_desc_t *)`。开启 `configSUPPORT_STATIC_ALLOCATION`，启动两个任务前初始化 MiniBuf、创建队列并检查句柄。以下三段分别放在初始化、发送任务和接收任务中。

```c
/* File scope */
static StaticQueue_t control;
static uint8_t storage[sizeof(mb_desc_t *)];
static QueueHandle_t q;

/* Startup */
q = xQueueCreateStatic(1, sizeof(mb_desc_t *), storage, &control);

/* Sender owns a filled pkt. On timeout it still owns pkt. */
if (xQueueSend(q, &pkt, 0) != pdPASS)
    mb_free(pkt);
pkt = NULL;

/* Receiver task */
mb_desc_t *rx = NULL;
if (xQueueReceive(q, &rx, portMAX_DELAY) == pdPASS) {
    /* Read rx here. */
    mb_free(rx);
}
```

## 3. 模拟 DMA 接收环 · `examples/dma_rx.c`

```sh
gcc -std=c99 -Wall -Wextra -Iports/host -Iinclude src/*.c examples/dma_rx.c -o dma_rx
./dma_rx
```

预期输出 `RX slot returns: 2, 2`。两个静态槽轮流模拟四次收包。默认配置须保留外部控制对象。挂接失败时驱动自行收回槽。成功后用 `mb_slice` 取只读载荷，释放原帧，切片继续持有槽。程序检查 `mb_header_ptr` 返回原槽地址加 1。这里范围连续，传 NULL 作为临时区，跨段时会返回 NULL。

本例在一个任务中执行。最后一次 `mb_free` 触发回调，之后才能复用槽。真机驱动须保证设备已停止写入，完成所有权交接及缓存维护后再挂接。驱动要为槽位状态和重新挂环提供同步。`MB_BF_DMA` 只表示能力，不能代替驱动。若最后一次释放发生在 ISR 且回调未标为 ISR 安全，任务或主循环还须调用 `mb_service`，等回调执行后才能复用。

## 接入现有板级工程

工程以 C99 编入 `src/*.c`（含 `mb_easy.c`），所有编译单元使用同一个端口。以下片段可放入已有 CMake 固件目标，假设目标名为 `firmware`，源码位于 `third_party/minibuf`。

```cmake
set(MB_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minibuf")
set(MB_PORT baremetal)  # FreeRTOS: freertos. RT-Thread: rtthread.
file(GLOB MB_SOURCES CONFIGURE_DEPENDS "${MB_ROOT}/src/*.c")
target_sources(firmware PRIVATE ${MB_SOURCES})
target_include_directories(firmware BEFORE PRIVATE "${MB_ROOT}/ports/${MB_PORT}" "${MB_ROOT}/include")
target_compile_features(firmware PRIVATE c_std_99)
```

- 裸机工程提供 CMSIS 的 `cmsis_compiler.h`。把初始化放在首次使用前，传感器处理放入主循环，按板级串口替换 `printf`。已有入口时不要再编入示例的 `main`。
- RTOS 工程提供相应内核、端口及配置头，移除 host 宏和 pthread 适配。按 `ports/README.md` 检查允许调用内核的中断优先级。不要在 ISR 中使用阻塞队列或普通互斥锁。
- RX 数组只是宿主模拟。上板要选 DMA 可访问的 SRAM。带 D-Cache 时将载荷与控制字段分开并按缓存行隔离，按芯片要求维护缓存。板级启动文件、链接脚本和驱动由实际工程提供。

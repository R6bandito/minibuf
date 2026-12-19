# MiniBuf

轻量级、纯静态内存（无 `malloc`）、支持零拷贝的嵌入式 C99 数据缓冲区管理组件。

## 核心设计特点

- **描述符与 Payload 分离**：描述符独占表示视图（`off` / `len` / `tot_len`），数据块挂引用计数，支持零拷贝共享与写时复制（COW）。
- **带外 4 字节控制表**：元数据与 Payload 分离存放，不污染 DMA Cache 行，支持 O(1) 地址反查与二次释放检测。
- **多级固定块池**：编译期静态分配，O(1) 分配与回收，支持保留水位（`reserve`）与 `FALLBACK_UP` 升级策略。
- **所有权与混合并发**：视图操作无锁，资源池与引用计数由短临界区保护，慢路径回调可通过侵入式回收链延后处理。

## 设计文档

- [架构设计报告 v0.1](docs/MiniBuf_架构设计_v0.1.md)
- [需求规格说明 v0.2](docs/needs.md)
- [架构与内存模型图示 (SVG / PNG / Mermaid)](docs/diagrams/)

## 目录结构

```text
minibuf/
├── docs/              设计文档与 22 张架构/内存模型图（SVG / PNG / Mermaid）
├── include/           公共头文件（配置、类型、端口层、池、描述符、缓冲区 API）
├── src/               核心实现（mb_pool.c / mb_desc.c / mb_buf.c）
├── tests/             分步单元测试与零拷贝收发模拟 Demo
├── build.ps1          Windows PowerShell 一键编译与分步测试脚本
└── CMakeLists.txt     CMake 构建脚本（C99）
```

## 快速构建与测试

### Windows PowerShell（需 MinGW `gcc`）

```powershell
# 分步测试
.\build.ps1 1
.\build.ps1 2
.\build.ps1 3

# 运行全部测试
.\build.ps1
```

### CMake

```bash
cmake -B build
cmake --build build
./build/test_m1
```

## 当前进度

- **已完成**：总体架构设计文档与图示（v0.1）、里程碑 1 框架代码与分步测试套件。
- **进行中**：里程碑 1 核心实现（`src/mb_pool.c` → `src/mb_desc.c` → `src/mb_buf.c`）。

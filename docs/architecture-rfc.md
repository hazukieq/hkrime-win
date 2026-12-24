# hkrime-win 技术路线验证与架构调研（RFC）

## 1. `hkrime-core` Windows 移植可行性审计

对 `hkrime-core` 全量源码的 POSIX 依赖审计结果显示，核心引擎向 Windows 移植的改造成本极低：

| 模块 | 当前状态 | Windows 适配工作量 |
|---|---|---|
| `src/core/mmap_file.cc`（55 行） | POSIX `open` / `mmap` / `munmap` | 新增 `#ifdef _WIN32` 分支：`CreateFileW` + `CreateFileMappingW` + `MapViewOfFile` |
| `src/core/atomic_file.cc`（46 行） | POSIX `mkstemp` / `fsync` / `rename` | 新增 `#ifdef _WIN32` 分支：临时文件 + `FlushFileBuffers` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING \| MOVEFILE_WRITE_THROUGH)` |
| `third_party/kenlm/` | 已原生包含 `_WIN32` 分支（`_open` / `CreateFileMapping`） | 基本零改动，在 MSVC CI 中编译验证即可 |
| `src/decoder/neural_ops.cc` | `<sys/auxv.h>` 已隔离在 `__linux__` 下；含 x86_64 AVX2/FMA 核 | Windows x64 直接可用；Windows ARM64 补充 `_M_ARM64` 宏即可 |
| 其余模块（`schema/`、`dict/`、`decoder/`、`decorator/`、`handwriting/`、`session/`） | 纯标准 C++17（`std::filesystem`、`std::fstream`、`std::fopen`） | 零 POSIX 依赖 |

> **UTF-8 路径零侵入策略**：在 `HkrimeServer.exe` 应用清单中声明 `<activeCodePage>UTF-8</activeCodePage>`（Windows 10 1903+ / Windows 11 原生支持），使 `std::fopen` / `std::ifstream` 直接原生支持中文路径（如 `%APPDATA%\hkrime`），无需在 `hkrime-core` 内大面积改写 `wchar_t`。

---

## 2. Windows 11 IME 架构路线对比与选型

| 维度 | 方案 A（推荐）：薄 TSF COM DLL + `HkrimeServer.exe` + Named Pipe + Direct2D | 方案 B：Rust (`windows-rs`) TSF DLL + FFI | 方案 C：单进程胖 TSF DLL（直接嵌入 `hkrime-core`） |
|---|---|---|---|
| **UWP / AppContainer 兼容性** | 高（Named Pipe 授予 `S-1-15-2-1` ALL APPCONTAINERS 权限即可穿透沙盒） | 高 | **不可行**（沙盒内无法读写 `%APPDATA%\hkrime`） |
| **宿主稳定性与内存占用** | 极高（DLL < 200 KB；词典/KenLM/Transformer 仅在 Server 加载 1 份，无 `*.hkudb` 并发锁冲突） | 高 | **差**（每个应用加载一份词典，崩溃直接拖垮宿主） |
| **多架构支持（x64/x86/ARM64）** | 3 个极薄 DLL 共用 1 个 Server 进程，WOW64 32 位旧程序无缝兼容 | 同左 | 需为每个架构维护完整重型 DLL |
| **与现有生态协同成本** | 极低（纯 C++17/20，与 `hkrime-core` / `ibus-hkrime` 工具链和 C API 完全同构） | 中高（Rust + MSVC C++17 混合链接与调试成本高） | 低但架构缺陷致命 |
| **成熟开源参考** | `rime/weasel`（纯 TSF + Direct2D/DirectComposition）、`metasequoia-ime` | 少量实验项目 | 已被 Windows 10/11 淘汰 |

**结论**：采用 **方案 A**（薄 TSF COM DLL + 独立 `HkrimeServer.exe` + Named Pipe IPC + Direct2D/DirectWrite 候选窗），不兼容已废弃的 IMM32。

---

## 3. 核心模块设计

1. **薄 TSF 前端（`HkrimeTsf.dll`：`x64` / `x86` / `arm64`）**
   - 实现 `ITfTextInputProcessorEx`、`ITfKeyEventSink`、`ITfCompositionSink`、`ITfThreadMgrEventSink`。
   - 按键事件通过 Named Pipe 转发至 `HkrimeServer.exe`，接收精简响应（`commit_text` / `preedit` / `caret_rect` / `handled`）后更新 `ITfContext` 组合串。
   - 严格处理焦点切换与快速切窗（参考 Windows 11 24H2 Electron/Telegram 焦点生命周期问题）。
2. **后台引擎与 UI 服务（`HkrimeServer.exe`）**
   - 静态链接 `hkrime-core`（`/MT` 静态 CRT，零外部运行时依赖），单实例管理 `HkEngine*` 与按会话隔离的 `HkSession*`。
   - Named Pipe 安全描述符显式授权 `ALL APPLICATION PACKAGES`（`S-1-15-2-1`）与当前登录用户，确保 UWP / Edge / Terminal / 微信 / Office 全部可连通。
   - 使用 **Direct2D + DirectWrite + DWM Win11 圆角** 绘制悬浮候选窗（Per-Monitor V2 DPI 感知，复用 `hkrime/DESIGN.md` `6dp` 圆角与 10 色 `ThemePalette`）。
3. **跨端行为锚定**
   - 与 Android 外设键盘模式及 `ibus-hkrime` 保持一致：`Ctrl + Shift + /` 方案与候选窗菜单、`[`/`]`/`/`/`\`/`~` 歧义中文标点候选、未使用字母（如客语 `w/y/x`）原样进 preedit 并 `Enter` 上屏、`Shift+Delete` 删词、`Backspace` 撤回。
   - 用户目录统一为 `%APPDATA%\hkrime\`（`config.toml`、`schemas/*.toml`、`dicts/*.tsv`、`models/*`、`userdb/*.hkudb`、`logs/win-YYYYMMDD.log`）。

---

## 4. 无本地 Windows 主机的验证与推进路线

在当前 Linux 开发环境下，借助 **GitHub Actions `windows-2025` / `windows-2022`（MSVC + Ninja + CMake）** 实现全自动编译与回归：

- **M0（内核跨平台验证）**：在 `hkrime-core` 补齐 `mmap_file.cc` / `atomic_file.cc` 的 `_WIN32` 实现，新增 Windows CI 跑通全部 101 项 C++ 单测。
- **M1（Server + IPC 闭环）**：实现 `HkrimeServer.exe` 与 Named Pipe 协议（含 AppContainer ACL），在 Windows CI 上运行端到端 Pipe 协议集成测试。
- **M2（TSF DLL + Direct2D 候选窗）**：实现薄 TSF COM DLL 与 Direct2D 候选窗，提供注册/卸载脚本并在 Win11 虚拟机/实机验证（记事本、Chrome、VS Code、微信、UWP 设置）。
- **M3（首选项、手写/符号与安装包）**：补齐设置引导、手写/符号面板与 Inno Setup 安装包（`HkrimeSetup.exe`），同步发布至 GitHub Releases。

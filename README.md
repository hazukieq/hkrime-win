# hkrime-win

[hkrime](https://github.com/hazukieq/hkrime) 的 Windows 10/11（TSF）桌面端前端，底层由零外部依赖 C++17 核心引擎 [hkrime-core](https://github.com/hazukieq/hkrime-core) 驱动。

> 当前状态：**架构调研与工程筹备阶段**（参见 [docs/architecture-rfc.md](docs/architecture-rfc.md)）。

## 规划架构

- **薄 TSF COM DLL（x64 / x86 / ARM64）**：仅负责按键捕获、组合串（`ITfComposition`）与光标位置同步，不携带词典与模型，绝不拖垮宿主进程。
- **独立后台引擎 `HkrimeServer.exe`**：静态嵌入 `hkrime-core`，通过带 AppContainer ACL（`S-1-15-2-1`）的 Named Pipe 与 TSF DLL 通信，兼容 Win32、UWP、Electron 与高权限窗口。
- **Direct2D / DirectWrite 候选窗**：Per-Monitor V2 高分屏适配，复用 [hkrime DESIGN.md](https://github.com/hazukieq/hkrime/blob/main/DESIGN.md) 配色与 `6dp` 圆角规范。
- **跨端一致性**：与 Android 外设键盘模式及 [hkrime-ibus](https://github.com/hazukieq/hkrime-ibus) 共享 `.toml` 方案、`.tsv` 词库与快捷键行为。

## 生态与许可

- **Android 端**：[hkrime](https://github.com/hazukieq/hkrime)
- **核心引擎**：[hkrime-core](https://github.com/hazukieq/hkrime-core)
- **Linux 桌面端**：[hkrime-ibus](https://github.com/hazukieq/hkrime-ibus)
- **开源协议**：[GPLv3-or-later](LICENSE)

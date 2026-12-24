<h1 align="center">hkrime-win</h1>

<p align="center">
  <b>Windows 10/11 (TSF) Desktop Frontend for <a href="https://github.com/hazukieq/hkrime">hkrime</a></b><br/>
  Powered by <a href="https://github.com/hazukieq/hkrime-core"><code>hkrime-core</code></a> · Direct2D / DirectWrite UI · Out-of-Process TSF Architecture
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3--or--later-blue.svg" alt="License: GPLv3-or-later" /></a>
  <img src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4.svg" alt="Windows 10/11 x64" />
  <img src="https://img.shields.io/badge/Framework-TSF%20%2B%20Direct2D-0675EC.svg" alt="TSF + Direct2D" />
</p>

---

**hkrime-win** 是 [hkrime](https://github.com/hazukieq/hkrime) 的官方 Windows 10/11（TSF）桌面端适配，采用薄 TSF COM DLL + 独立后台服务 `HkrimeServer.exe` 架构，内置零依赖 C++17 核心引擎 [hkrime-core](https://github.com/hazukieq/hkrime-core)，支持高峰客语、雾凇拼音、小鹤双拼、五笔、笔画等 `.toml` / `.tsv` 方案，附带 Direct2D 设置窗口、手写面板、符号表情面板与剪切板历史。

## 快速安装（Windows 10/11 x64）

1. 从 [GitHub Releases](https://github.com/hazukieq/hkrime-win/releases) 下载最新安装包 `HkrimeSetup-*-x64.exe` 并双击安装。
2. 安装向导会自动完成 UWP 沙盒权限配置、TSF 服务注册与系统输入法添加，结束后自动打开 **首次配置引导**。
3. 在引导页按需下载公开文法模型（`hakka.klm` / `zh-hans.klm`），按 `Win + Space` 切换至 **HKRIME 客语输入法** 即可开始输入。

> 用户数据与配置位于 `%APPDATA%\hkrime\`（统一 `config.toml` / `state.toml` / `themes/*.json`）。

## 常用快捷键

| 快捷键 | 功能 |
|---|---|
| `Shift` | 切换中 / 英文模式 |
| `Ctrl + Shift + ?` | 打开快捷设置菜单 |
| `Ctrl + Shift + ,` | 符号与表情面板 |
| `Ctrl + Shift + .` | 剪切板历史面板 |
| `Ctrl + Shift + ;` | 离线手写输入面板 |

## 从源码构建

依赖：Visual Studio 2022（MSVC x64）、CMake ≥ 3.20、Ninja、[hkrime-core](https://github.com/hazukieq/hkrime-core) 源码，打包安装包另需 Inno Setup 6/7。

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DHKRIME_CORE_DIR=C:\dev\hkrime-core
cmake --build build

# 打包 Windows 安装程序（输出至 installer\dist\）
powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1
```

## 生态与许可

- **Android 端**：[hkrime](https://github.com/hazukieq/hkrime)
- **核心引擎**：[hkrime-core](https://github.com/hazukieq/hkrime-core)
- **Linux 桌面端**：[hkrime-ibus](https://github.com/hazukieq/hkrime-ibus)
- **方言资料**：[Yulin-gaofeng-hakka](https://github.com/hazukieq/Yulin-gaofeng-hakka)
- **开源协议**：[GPLv3-or-later](LICENSE)

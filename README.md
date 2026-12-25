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

**hkrime-win** 是 [hkrime](https://github.com/hazukieq/hkrime) 的官方 Windows 10/11（TSF）桌面端适配，采用薄 TSF COM DLL + 独立后台服务 `HkrimeServer.exe` 架构，内置零依赖 C++17 核心引擎 [hkrime-core](https://github.com/hazukieq/hkrime-core)，统一打包 [hkrime-builtin-schemas](https://github.com/hazukieq/hkrime-builtin-schemas) 全部 8 套公开方案（遵循 hkrime 方案规范 `.toml` / `.tsv` 与多方案共用词库），附带 WebView2 设置面板（含关于/内置 Wiki、自定义配置目录与跨设备无损同步）、Direct2D 候选窗与手写/符号/剪切板面板。

## 快速安装（Windows 10/11 x64）

1. 从 [GitHub Releases](https://github.com/hazukieq/hkrime-win/releases) 下载最新安装包 `HkrimeSetup-*-x64.exe` 并双击安装。
2. 安装向导会自动完成 UWP 沙盒权限配置、TSF 服务注册与系统输入法添加，结束后自动打开 **首次配置引导**。
3. 在引导页按需从 [hkrime-model](https://github.com/hazukieq/hkrime-model) 下载公开离线模型（`hakka.klm` / `zh-hans.klm` / `zh-hans_tlm.bin` / `hkhw.bin`，SHA-256 校验），按 `Win + Space` 切换至 **HKRIME 客语输入法** 即可开始输入。

> 用户数据与配置默认位于 `%APPDATA%\hkrime\`（统一 `config.toml` / `state.toml` / `themes/*.json`），支持在「常规 → 目录与跨设备同步」中更换配置目录或绑定共享同步文件夹，也可通过托盘右键快捷切换方案与触发同步。

## 常用快捷键

| 快捷键 | 功能 |
|---|---|
| `Shift` | 切换中 / 英文模式 |
| `Ctrl + Shift + /` · `F4` | 打开快捷设置菜单（可在「常规」中关闭） |
| `Ctrl + Shift + ,` | 符号与表情面板 |
| `Ctrl + Shift + .` | 剪切板历史面板 |
| `Ctrl + Shift + ;` | 离线手写输入面板 |

## 从源码构建

依赖：Visual Studio 2022（MSVC x64）、CMake ≥ 3.20、Ninja、[hkrime-core](https://github.com/hazukieq/hkrime-core) 源码，打包安装包另需 Inno Setup 6/7。

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DHKRIME_CORE_DIR=C:\dev\hkrime-core
cmake --build build

# 打包 Windows 安装程序（默认从 ..\hkrime-builtin-schemas 打包，输出至 installer\dist\）
powershell -ExecutionPolicy Bypass -File installer\build_installer.ps1

# 运行设置前端 UI 与 C++ 桥接契约测试（跨平台 Node + Headless Chrome）
node scripts/test_settings_ui.mjs
```

## 答疑解惑

### 1. 打字偶发卡顿、按空格不能即时上屏或突然连发粘键？
若在引擎空载状态下出现偶发按键延迟、空格无响应或单字母异常连发，请**优先排查 2.4G 无线键盘射频干扰这一隐蔽原因**：
- 相邻 USB 3.0 接口连接手机数据线、移动硬盘或高速扩展坞时会产生强烈的 2.4GHz 宽频噪声，容易导致 2.4G 无线键盘接收器丢包（尤其是抬起包丢失引发粘键连发或重传延迟）。
- 可切换有线连接或笔记本自带键盘快速对照验证；如确认为无线干扰，请将 2.4G 接收器移至远离 USB 3.0 设备的 USB 2.0 接口（或使用短延长线）并检查键盘电量。

### 2. 不需要中英混输候选如何关闭？
- 打开 **hkrime 设置 → 常规 → 输入辅助 → 中英混输** 关闭即可，关闭后仅保留中文候选。

## 生态与许可

- **Android 端**：[hkrime](https://github.com/hazukieq/hkrime) · **用户 Wiki**：[Hkrime Wiki](https://github.com/hazukieq/Hkrime/wiki)
- **核心引擎**：[hkrime-core](https://github.com/hazukieq/hkrime-core)
- **Linux 桌面端**：[hkrime-ibus](https://github.com/hazukieq/hkrime-ibus)
- **公开资源**：[hkrime-builtin-schemas](https://github.com/hazukieq/hkrime-builtin-schemas)（8 套方案） · [hkrime-model](https://github.com/hazukieq/hkrime-model)（公开模型）
- **方言资料**：[Yulin-gaofeng-hakka](https://github.com/hazukieq/Yulin-gaofeng-hakka)
- **开源协议**：[GPLv3-or-later](LICENSE)

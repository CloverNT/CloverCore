# CloverCore

QQNT 的跨平台插件运行时与开发框架，支持 C++、JavaScript 及混合插件，提供桌面端（Electron）与无头（Headless）两种运行模式。

[![Documentation](https://img.shields.io/badge/Docs-clovernt.github.io-10b981?style=flat-square)](https://clovernt.github.io/docs/core)
[![License: LGPL v3](https://img.shields.io/badge/License-LGPL_3.0-blue.svg?style=flat-square)](./LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus)](https://en.cppreference.com/w/cpp/23)
[![TypeScript](https://img.shields.io/badge/SDK-%40clovernt%2Fsdk-3178C6?style=flat-square&logo=typescript)](https://www.npmjs.com/package/@clovernt/sdk)

## 文档与资源

完整的使用说明、插件开发指南与 API 参考请查阅文档站：

- 文档首页：[clovernt.github.io/docs/core](https://clovernt.github.io/docs/core)
- 安装与部署：[安装指南](https://clovernt.github.io/docs/core/getting-started/installation)
- API 参考：[C++ API](https://clovernt.github.io/docs/core/api) · [JavaScript SDK](https://clovernt.github.io/docs/core/js-api)
- 插件模板：[NativePluginTemplate](https://github.com/CloverNT/NativePluginTemplate) · [JsPluginTemplate](https://github.com/CloverNT/JsPluginTemplate)
- JavaScript SDK：[@clovernt/sdk](https://www.npmjs.com/package/@clovernt/sdk)

## 支持平台

| 操作系统 | 架构 | 运行模式 | 动态库文件 |
| --- | --- | --- | --- |
| Windows | `x86_64`、`arm64` | Desktop / Headless | `CloverCore.dll` |
| Linux | `x86_64`、`arm64` | Desktop / Headless | `CloverCore.so` |
| macOS | `x86_64`、`arm64` | Desktop / Headless | `CloverCore.dylib` |

## 安装

CloverCore 作为核心插件运行在 CloverLoader 之上，部署前需准备对应平台的 CloverLoader。

> [!NOTE]
> CloverLoader 本体不公开发布，请自行获取。其公开 C/C++ SDK 头文件位于 [CloverLoader-Release](https://github.com/CloverNT/CloverLoader-Release)。

前往 [Releases](https://github.com/CloverNT/CloverCore/releases) 或 [GitHub Actions](https://github.com/CloverNT/CloverCore/actions) 下载与平台及运行模式对应的发行包，解压后将 `CloverCore` 目录放入 `plugins/` 目录并启动 `CloverLoader`。详细配置与排障说明见[安装与部署文档](https://clovernt.github.io/docs/core/getting-started/installation)。

## 仓库结构

| 目录 | 说明 |
| --- | --- |
| `include/CloverNT/` | 公开 C++ API 与内部模块头文件 |
| `src/` | 原生运行时、插件管理、桥接层、JavaScript 宿主及 NT 子系统实现 |
| `framework/` | Electron 主进程、预加载与渲染进程框架及 `@clovernt/sdk` 工作区 |
| `tests/` | C++ 单元测试 |
| `tools/` | TypeScript 绑定声明生成器（`CloverDtsGen`）等构建工具 |

## 从源码构建

### 环境要求

- CMake 4.0 及以上、Ninja
- LLVM/Clang 22 及以上（Windows 使用 `clang-cl` 并配合 MSVC SDK；Linux 使用 `clang-22` / `clang++-22`；macOS 使用 Xcode Command Line Tools 自带 `clang` / `clang++`）
- Node.js 24 及以上、pnpm 12（用于构建与测试 `framework/`）

> [!NOTE]
> Windows 与 Linux 在 CMake 配置阶段会自动拉取匹配 `__Cr` ABI 命名空间的预构建 `libc++`，以及对应运行模式的宿主依赖（`qqnt-sdk` 或 `libnode`）；macOS 使用系统 SDK 的 `libc++`。请勿在 Windows 或 Linux 上手动切换为系统默认 C++ 标准库。

### 构建与测试

通过 `-D CLOVER_RUNTIME_MODE=desktop`（默认）或 `-D CLOVER_RUNTIME_MODE=headless` 指定目标运行模式。

```bash
# 1. 配置 CMake
# Windows（需在 MSVC 开发环境中执行）：
cmake -S . -B build -G Ninja -D CLOVER_RUNTIME_MODE=desktop -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang-cl -D CMAKE_CXX_COMPILER=clang-cl
# Linux：
cmake -S . -B build -G Ninja -D CLOVER_RUNTIME_MODE=desktop -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang-22 -D CMAKE_CXX_COMPILER=clang++-22
# macOS：
cmake -S . -B build -G Ninja -D CLOVER_RUNTIME_MODE=desktop -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang -D CMAKE_CXX_COMPILER=clang++

# 2. 同步 C++ 绑定生成的 TypeScript 类型声明，并构建 framework 与 SDK
cmake --build build --target CloverSyncDts
pnpm --dir framework install --frozen-lockfile
pnpm --dir framework run typecheck
pnpm --dir framework run build

# 3. 编译原生模块与单元测试，自动生成发行目录
cmake --build build

# 4. 运行测试
ctest --test-dir build --output-on-failure
pnpm --dir framework test
```

构建完成后，完整部署目录位于 `build/dist/CloverCore/`，可直接复制到 `plugins/` 目录使用；`framework/dist/sdk/` 为 `@clovernt/sdk` 的发布产物。

## 交流

- QQ 群：`1097520805`（除此群外暂无其他讨论群）

## 开源许可

本项目采用 [GNU Lesser General Public License v3.0 (LGPL-3.0)](./LICENSE) 许可协议。

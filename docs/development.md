# 构建、测试与源码导航

[项目首页](../README.md) · [文档中心](README.md)

## 构建选项

在[快速开始](../README.md#快速开始)的配置命令后追加 `-D选项名=值`。例如只构建库时可关闭 CLI 和测试，使用 `-DREA_JACKCESS_BUILD_CLI=OFF -DBUILD_TESTING=OFF`。

[CMake 配置](../CMakeLists.txt)中的 `REA_JACKCESS_BUILD_CLI`、`REA_JACKCESS_BUILD_PGEO`、`REA_JACKCESS_INSTALL`（默认 ON）；`REA_JACKCESS_BUILD_FUZZERS` 仅 Clang，默认 OFF，见 [`fuzz/README.md`](../fuzz/README.md)。

Windows CI 使用 MSVC 和 vcpkg 的 `zlib:x64-windows-static-md`。MSYS2 UCRT64 下需把 `C:\msys64\ucrt64\bin` 加入 `PATH`（编译器子进程依赖其中的 DLL），并显式指定 `g++.exe`、`gcc.exe` 和 `ninja.exe`。

## 动态库与 CI 安装包

默认构建将核心和 PGeo 编入一个动态库。下游只需链接 `rea_jackcess::core`。旧的 `rea_jackcess::pgeo` 是兼容目标，关闭 `REA_JACKCESS_BUILD_PGEO` 后不提供该目标。若只需要动态库，可同时关闭 CLI 和测试，保留 PGeo 默认值。

```sh
cmake -S . -B build/runtime-only -DREA_JACKCESS_BUILD_CLI=OFF -DBUILD_TESTING=OFF
cmake --build build/runtime-only --config Release
cmake --install build/runtime-only --config Release --prefix build/package
```

| CI 平台 | 项目运行库 |
|---|---|
| Windows x64 | `bin/rea_jackcess.dll` |
| Linux x86_64、ARM64 | `lib/librea_jackcess.so` |
| macOS Intel、Apple Silicon | `lib/librea_jackcess.dylib` |

[CI](https://github.com/EdgarLQS/rea-jackcess/actions/workflows/ci.yml) 的安装包还包含 CLI、头文件和 CMake 配置。Windows 的 `.lib` 是链接时使用的导入库。部署时把 DLL 放在应用程序旁边或加入 PATH。Linux 和 macOS 使用系统 zlib，所有平台均需兼容的 C++ 运行时。升级时请使用干净的安装目录，避免旧静态库残留。

## 运行回归测试

```sh
(cd build && ctest --output-on-failure)
```

默认启用 `BUILD_TESTING`。部分用例缺少语料时会返回 77（Skipped）或不注册。先查[语料清单](../tests/fixtures/README.md)，将生成文件放到 `REA_JACKCESS_FIXTURE_DIR`（默认 `build/fixtures`），重新配置、构建并复测。记录实际运行与跳过的用例。

## 仓库结构

| 目录 | 职责 |
|---|---|
| `include/rea_jackcess/` | 对外 C++ 接口（`Database`、`Table`、`RowCursor`、`Value`、CSV、PGeo 等） |
| `src/` | 内部实现：`api`、`format`、`page`、`catalog`、`value`、`index`、`io`、`expression`、`write`、`util` |
| `adapters/pgeo/` | 编入主库的 PGeo 适配层 `rea_jackcess::pgeo`，仅依赖核心公开 API |
| `tools/cli/` | `rea-jackcess` 命令行工具 |
| `tools/validation/` | 与固定 Jackcess 5.2.0 的对照脚本和 Java 探针 |
| `tests/` | CTest 单元与格式回归；样本缺失的用例返回 77 或跳过注册 |
| `plan/Jackcess-C++重写/` | 计划、能力矩阵、路线图、已知差异与发布记录 |

修改前查阅[源码架构](../src/ARCHITECTURE.md)、[贡献指南](../CONTRIBUTING.md)和[协作指南](../AGENTS.md)。

## 使用预设

CMake 3.21 及以上版本可在仓库根目录运行以下命令。每个预设使用独立的 `build/<预设名>` 目录。CMake 3.16 至 3.20 仍可使用[默认构建命令](../README.md#快速开始)。

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
ctest --preset dev -L '^index$'
```

| 预设 | 用途 |
|---|---|
| `dev` | Debug 日常开发 |
| `release` | Release 优化构建 |
| `asan` | 使用支持 AddressSanitizer 和 UBSan 的编译器排查内存与未定义行为 |
| `core-only` | 关闭 CLI、PGeo 和测试，仅构建核心库，无测试预设 |
| `full` | RelWithDebInfo，显式启用 CLI、PGeo 和测试，语料仍需单独准备 |

用 `ctest --preset dev --print-labels` 查看标签。按功能选择 `read`、`write`、`index`、`cli`、`pgeo`，按格式选择 `jet3`、`jet4`、`ace`。同一个用例可有多个标签。标签用于筛选，发版前仍应跑完整测试并核对跳过项。

测试按领域在 [tests/suites](../tests/suites/) 注册，公共断言在 [tests/support](../tests/support/)。增加用例时保持测试名稳定，并检查[标签规则](../tests/CMakeLists.txt)。验证安装包时可运行[下游示例](../examples/README.md)。

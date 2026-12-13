# 构建、测试与源码导航

[项目首页](../README.md) · [文档中心](README.md)

## 构建选项

在[快速开始](../README.md#快速开始)的配置命令后追加 `-D选项名=值`。例如只构建库时可关闭 CLI 和测试，使用 `-DREA_JACKCESS_BUILD_CLI=OFF -DBUILD_TESTING=OFF`。

[CMake 配置](../CMakeLists.txt)中的 `REA_JACKCESS_BUILD_CLI`、`REA_JACKCESS_BUILD_PGEO`、`REA_JACKCESS_INSTALL`（默认 ON）；`REA_JACKCESS_BUILD_FUZZERS` 仅 Clang，默认 OFF，见 [`fuzz/README.md`](../fuzz/README.md)。

Windows 仅用于本机开发验证，不在发布平台范围内。MSYS2 UCRT64 下需把 `C:\msys64\ucrt64\bin` 加入 `PATH`（编译器子进程依赖其中的 DLL），并显式指定 `g++.exe`、`gcc.exe` 和 `ninja.exe`。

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
| `adapters/pgeo/` | 独立 PGeo 适配层 `rea_jackcess::pgeo`，仅依赖核心公开 API |
| `tools/cli/` | `rea-jackcess` 命令行工具 |
| `tools/validation/` | 与固定 Jackcess 5.2.0 的对照脚本和 Java 探针 |
| `tests/` | CTest 单元与格式回归；样本缺失的用例返回 77 或跳过注册 |
| `plan/Jackcess-C++重写/` | 计划、能力矩阵、路线图、已知差异与发布记录 |

修改前查阅[源码架构](../src/ARCHITECTURE.md)、[贡献指南](../CONTRIBUTING.md)和[协作指南](../AGENTS.md)。

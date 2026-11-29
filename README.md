# rea-jackcess

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

`rea-jackcess` 是 Java [Jackcess](https://github.com/spannm/jackcess) 的 C++17 原生重写，对齐固定基线 Jackcess 5.2.0 的公开能力与可观察行为。发布平台为 Linux x86_64/ARM64；核心库不依赖 JVM、libmdb 或 GDAL。

当前重点是**只读**：Jet3、Jet4 V2000/V2003（含 Generic Jet4）和 ACE V2007/V2010/V2016/V2019 的普通表读取，以及 ACE 复杂列、PGeo 原始载荷与 CSV 导入导出。只读路线图完成 20/21，仅剩真实 AR-10（非标记 LONG 复杂外键）未取得语料；发布承诺、已知差异与证据见[可读特性与已知差异](plan/Jackcess-C++重写/16-可读特性与已知差异.md)和[只读发布记录](plan/Jackcess-C++重写/17-只读发布记录.md)。

Jet4 V2000/V2003 另有已实现的写入能力（建库建表、索引、行增删改、外键关系与级联、属性块、链接表），属于开发中的 API，不在首期只读发布承诺内；ACE/Jet3 写入、复杂列写入、查询与表达式执行未实现。写入路线随只读验收后独立推进，见[普通表可编辑实施计划](plan/Jackcess-C++重写/18-普通表可编辑实施计划.md)；完整写入对齐另立计划。

## 快速开始

依赖 CMake 3.16+、支持 C++17 的编译器和 zlib。

```sh
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
./build/rea-jackcess --version
```

安装后可供 CMake 和 pkg-config 下游使用：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build && cmake --install build
```

```cmake
find_package(rea_jackcess CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE rea_jackcess::core)   # PGeo 适配器为 rea_jackcess::pgeo
```

构建选项：`REA_JACKCESS_BUILD_CLI`、`REA_JACKCESS_BUILD_PGEO`、`REA_JACKCESS_INSTALL`（默认 ON）；`REA_JACKCESS_BUILD_FUZZERS` 仅 Clang，默认 OFF，见 [`fuzz/README.md`](fuzz/README.md)。

Windows 仅用于本机开发验证，不在发布平台范围内。MSYS2 UCRT64 下需把 `C:\msys64\ucrt64\bin` 加入 `PATH`（编译器子进程依赖其中的 DLL），并显式指定 `g++.exe`、`gcc.exe` 和 `ninja.exe`。

## CLI

`rea-jackcess` 提供 `--help`、`--version`、`create <file> <v2000|v2003>`、`inspect <file>`、`canonical <file> [--code-page <n>]`、`export <db> <table> <csv> [--header]` 和 `import <db> <table> <csv> [--header]`。`canonical` 输出已支持 schema、索引定义和行值的 JSON，是与固定 JAR 对照的主要入口。

## 能力概览

| 范围 | 状态 |
|---|---|
| 只读 | Jet3（代码页 1252/819/28591/936/932/1251）、Jet4 V2000/V2003/Generic、ACE V2007/V2010/V2016/V2019 普通表；列/索引/关系/属性/保存查询目录；多值/附件/版本历史/unsupported 复杂值类型化读取；计算列与 `EXT_DATE_TIME` 已存结果（不求值）；CSV 导入导出；PGeo 图层/OBJECTID/属性/原始 SHAPE |
| 写入 | 仅 Jet4 V2000/V2003：空库与空表创建、单列与复合索引、行追加/更新/删除、外键关系与级联、属性块保存、链接表登记；开发中 |
| 加密 | `DatabaseOptions::page_codec` 只读解码页 1 及以后；无 codec 时以 `unsupported_operation` 拒绝编码/MSISAM 库 |
| 未实现 | ACE/Jet3 写入、复杂列写入、查询与表达式执行、加密页解密、ODBC 直连、GDAL 几何解码、表/索引删除 |

更细的 API 边界见 [`src/ARCHITECTURE.md`](src/ARCHITECTURE.md) 和公开头文件；逐项验证状态见[能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)。

## 仓库结构

| 目录 | 职责 |
|---|---|
| `include/rea_jackcess/` | 对外 C++ 接口（`Database`、`Table`、`RowCursor`、`Value`、CSV、PGeo 等） |
| `src/` | 内部实现：`api`、`format`、`page`、`catalog`、`value`、`index`、`write`、`util` |
| `adapters/pgeo/` | 独立 PGeo 适配层 `rea_jackcess::pgeo`，仅依赖核心公开 API |
| `tools/cli/` | `rea-jackcess` 命令行工具 |
| `tools/validation/` | 与固定 Jackcess 5.2.0 的对照脚本和 Java 探针 |
| `tests/` | CTest 单元与格式回归；样本缺失的用例返回 77 或跳过注册 |
| `plan/Jackcess-C++重写/` | 计划、能力矩阵、路线图、已知差异与发布记录 |

## 文档入口

- [源码架构](src/ARCHITECTURE.md)
- [计划总览](plan/Jackcess-C++重写/README.md)
- [能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)
- [可读特性与已知差异](plan/Jackcess-C++重写/16-可读特性与已知差异.md)
- [只读发布记录](plan/Jackcess-C++重写/17-只读发布记录.md)
- [普通表可编辑实施计划](plan/Jackcess-C++重写/18-普通表可编辑实施计划.md)
- [实施工作包](plan/Jackcess-C++重写/01-实施工作包.md)与[验收门槛](plan/Jackcess-C++重写/02-验收与发布门槛.md)
- [AI 协作指南](AGENTS.md)

## 许可证与参与

本项目以 [Apache License 2.0](LICENSE) 发布，并非 Jackcess 官方项目；上游归属和第三方资源见 [`NOTICE`](NOTICE)。参与方式见 [`CONTRIBUTING.md`](CONTRIBUTING.md)；安全问题请按 [`SECURITY.md`](SECURITY.md) 私下报告，不要提交公开 issue。

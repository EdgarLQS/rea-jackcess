# rea-jackcess

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**项目已停止主动维护。** Issue、PR 和私密安全报告入口继续保留，回复、合并、安全修复和后续发布均无承诺。需要持续开发时可 fork，构建与验证流程见[贡献指南](CONTRIBUTING.md)。

`rea-jackcess` 是独立的 C++17 原生 MDB/ACCDB 库，以 Jackcess 5.2.0 为兼容基线，采用 Apache-2.0 许可证。核心库依赖 zlib，运行时无需 JVM、libmdb 或 GDAL。

默认将核心和 PGeo 打包成一个动态库。Windows、Linux 和 macOS 的安装包与部署说明见[开发指南](docs/development.md#动态库与-ci-安装包)。

## 快速开始

在 Linux 上准备 CMake 3.16+、C++17 编译器和 zlib 开发包。在仓库根目录执行以下命令，读取随仓库提供的[只读样本](test_data_only_read/README.md)。

```sh
cmake -S . -B build
cmake --build build
./build/rea-jackcess --version
./build/rea-jackcess inspect test_data_only_read/test_mdb.mdb
```

## 使用与开发

| 目标 | 从这里开始 |
|---|---|
| 查看格式、输出 JSON、导入或导出 CSV | [命令行指南](docs/cli.md) |
| 安装库并读取用户表 | [C++ 集成](docs/cpp.md) · [可运行示例](examples/README.md) |
| 判断已有数据库能否编辑 | [格式支持与写入限制](docs/compatibility.md) |
| 运行测试、定位源码 | [开发指南](docs/development.md) |
| 查找设计、验证证据与历史版本 | [文档中心](docs/README.md) · [变更日志](CHANGELOG.md) |

**Jet3 只读。** Jet4 和 ACE 支持部分写入操作，请在数据库副本上验证。保存查询可读取，暂不支持通用 SQL 执行。

## 许可证与参与

本项目以 [Apache License 2.0](LICENSE) 发布，并非 Jackcess 官方项目；上游归属和第三方资源见 [`NOTICE`](NOTICE)。构建约定与 fork 指南见 [`CONTRIBUTING.md`](CONTRIBUTING.md)；安全问题请按 [`SECURITY.md`](SECURITY.md) 私下报告，不要提交公开 issue。

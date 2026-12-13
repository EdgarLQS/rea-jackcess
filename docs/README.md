# rea-jackcess 文档中心

[项目首页](../README.md) · [变更日志](../CHANGELOG.md) · [安全报告](../SECURITY.md)

## 使用数据库

- **运行完整示例**。用[独立 CMake 工程](../examples/README.md)创建数据库、编辑副本并导出 CSV。
- **首次读取**。按[快速开始](../README.md#快速开始)构建，在[命令行指南](cli.md)中查看样本结构、导出 JSON 或 CSV。
- **集成到应用**。按 [C++ 示例](cpp.md)安装 CMake 包、链接核心库并统计用户表行数。完整声明见[公开头文件](../include/rea_jackcess/)。
- **准备写入**。先查[格式支持与写入限制](compatibility.md)，再按[能力矩阵](../plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)核对具体操作。读取差异另见[已知差异](../plan/Jackcess-C++重写/16-可读特性与已知差异.md)。

## 开发与验证

| 要解决的问题 | 参考资料 |
|---|---|
| 如何配置构建、运行测试、提交修改？ | [开发指南](development.md) · [贡献指南](../CONTRIBUTING.md) · [AI 协作指南](../AGENTS.md) |
| 某个 API 在哪里实现？ | [源码架构](../src/ARCHITECTURE.md) · [接口契约](../plan/Jackcess-C++重写/08-接口契约.md) |
| 为什么测试被跳过？ | [语料清单](../tests/fixtures/README.md) · [真实样本说明](../test_data_only_read/README.md) |
| 如何复核行为和边界？ | [对照工具](../tools/validation/) · [模糊测试](../fuzz/README.md) · [验收门槛](../plan/Jackcess-C++重写/02-验收与发布门槛.md) |

## 版本与证据

CLI 显示的是 [CMake 项目版本](../CMakeLists.txt)。判断某项能力是否经过验证时，请核对记录中的提交、格式、样本和平台。

| 范围 | 证据入口 |
|---|---|
| 只读版本 `0.1.0` | [只读发布记录](../plan/Jackcess-C++重写/17-只读发布记录.md) |
| 普通表编辑候选 `0.2.0-edit-preview` | [实施计划](../plan/Jackcess-C++重写/18-普通表可编辑实施计划.md) · [里程碑记录](../plan/Jackcess-C++重写/19-普通表可编辑发布记录.md) |
| 后续写入变更 | [未发布变更](../CHANGELOG.md#unreleased) · [写入对齐记录](../plan/Jackcess-C++重写/21-完整写入对齐路线图.md) |

项目已停止主动维护。[历史计划与验证索引](../plan/Jackcess-C++重写/README.md)保留原始编号和[实施工作包](../plan/Jackcess-C++重写/01-实施工作包.md)，供复现与 fork 参考。

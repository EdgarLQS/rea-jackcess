# 历史资料归档

[文档中心](../docs/README.md) · [当前源码架构](../src/ARCHITECTURE.md) · [完整历史索引](Jackcess-C++重写/README.md)

这里保留 Jackcess 5.2.0 对齐过程中的原始编号、相对路径、提交与验收结果。文中的“当前”“待办”和估算时间对应各自记录日期。查找今天的实现位置请从源码架构进入。

## 按问题查证

| 问题 | 历史材料 |
|---|---|
| 基线如何确定，哪些行为已验证？ | [基线核验](Jackcess-C++重写/04-P0基线核验记录.md) · [能力矩阵](Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md) · [验收门槛](Jackcess-C++重写/02-验收与发布门槛.md) |
| 为什么公开接口这样设计？ | [接口契约](Jackcess-C++重写/08-接口契约.md) · [错误上下文](Jackcess-C++重写/14-只读错误分类与上下文.md) · [对象名语法](Jackcess-C++重写/20-对象名语法交接.md) |
| 如何追溯格式与适配器差异？ | [ACE 与复杂列](Jackcess-C++重写/07-ACE读取与复杂列实施计划.md) · [Jet3](Jackcess-C++重写/12-Jet3只读实施计划.md) · [PGeo](Jackcess-C++重写/13-PGeo原始载荷读取设计.md) |
| 有哪些已知限制和缺失语料？ | [语料盘点](Jackcess-C++重写/11-首期只读矩阵与语料盘点.md) · [外部条件](Jackcess-C++重写/15-外部条件与本地待办清单.md) · [已知差异](Jackcess-C++重写/16-可读特性与已知差异.md) |

## 按里程碑复现

1. **只读**。对照[只读路线图](Jackcess-C++重写/12-只读后续实施路线图.md)与[只读发布记录](Jackcess-C++重写/17-只读发布记录.md)确认目标格式和验证提交。
2. **普通表编辑**。从[实施计划](Jackcess-C++重写/18-普通表可编辑实施计划.md)定位操作，再查[候选里程碑记录](Jackcess-C++重写/19-普通表可编辑发布记录.md)中的工具、平台和结果。
3. **后续写入**。查阅[完整写入对齐路线图](Jackcess-C++重写/21-完整写入对齐路线图.md)中的具体样本与验证缺口。较早里程碑的成绩只适用于记录中的范围。

## 重构前后的文件位置

旧记录中的行号请在对应提交下查看。当前代码按职责拆分，以下入口可用于追踪同一操作。

| 旧路径 | 当前入口 |
|---|---|
| `src/api/database.cpp` | [数据库打开](../src/api/database.cpp) · [表操作](../src/api/table_access.cpp) · [游标](../src/api/row_cursor.cpp) · [创建](../src/api/database_create.cpp) |
| `src/write/jet4_row_writer.cpp` | [行写入](../src/write/row/) · [约束](../src/write/constraint/) · [索引](../src/write/index/) · [恢复](../src/write/transaction/) |
| `tests/CMakeLists.txt` | [套件注册](../tests/suites/) · [测试标签](../tests/CMakeLists.txt) |

# AI 协作指南

## 项目是什么

本仓库用 C++17 和 CMake 原生重写 Java Jackcess，以固定基线 Jackcess 5.2.0 的公开行为为参考。目标平台为 Linux x86_64 和 ARM64，核心库不依赖 JVM、libmdb 或 GDAL。原仓库已停止主动维护，现状以 [README](README.md) 和[能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)为入口。

## 开工前

1. 先检查实际分支、提交、工作树、源码和测试，再对照[源码架构](src/ARCHITECTURE.md)、[能力矩阵](plan/Jackcess-C++重写/03-Jackcess-5.2.0能力矩阵.md)和[历史验证索引](plan/Jackcess-C++重写/README.md)确认范围。
2. 核对 API 时以公开头文件及其实现为准。Jet3 只读，Jet4 和 ACE 的写入按已实现子集及限制判断。证据按测试、格式和提交归属。
3. Jackcess 行为以固定 5.2.0 源码提交、JAR 哈希及对应测试为准。历史 `MDB_REFERENCE_DIR` 材料可辅助复现，验证结果需注明实际使用的语料与环境。

## 实现约定

- 先沿用[源码架构](src/ARCHITECTURE.md)中的模块职责和依赖方向。当前已有 `api`、`format`、`page`、`catalog`、`value`、`index`、`io`、`expression`、`write`、`util` 包；新增构建目标应有实际代码。
- 公开接口使用 `rea_jackcess`，内部实现使用 `rea_jackcess::detail`。新 API 应对应 Jackcess 5.2.0 的明确行为和工作包；不发布没有实现支撑的空接口。
- 解析不可信文件时先检查长度、边界、页/行引用、整数溢出和循环；错误尽量带文件、页、表、行、列上下文。遇到未知或不支持结构要显式报错或保留原始字节，不静默重写。
- 核心格式和行为按 Jet/ACE 版本分别核对。写入验证使用副本；保留输入样本，记录哈希、工具版本、命令和结果。标明已验证、部分验证和待验证，不从单个样本推导普遍兼容性。
- 不提交新造的二进制数据库样本（`.mdb`、`.accdb` 等）。语料由 `tools/validation/` 的生成器写到构建目录（CMake 变量 `REA_JACKCESS_FIXTURE_DIR`，默认 `build/fixtures`）；文件缺失时对应用例返回 77，由 CTest 记为跳过。既有上游与基线语料保持不动。
- 唯一例外是已入库的真实样本 `test_data_only_read/test_mdb.mdb`：`tests/real_sample_test.cpp` 固定其 SHA-256，不得替换或再新增同类样本。仓库已公开，该样本随之可见；对外发布前按 `test_data_only_read/README.md` 的说明评估脱敏或替换。
- 上游版本升级按工作包的同步流程执行；不要在未完成差异评审和回归前更换 5.2.0 基线。

## 注释约定

公开 API 与内部头文件（`include/rea_jackcess/**/*.hpp`、`src/**/*.hpp`）使用英文 Doxygen 风格注释：`///` 块写在声明上方，逐项给出作用、每个参数含义、返回值与抛出（`DatabaseErrorCode` 或标准异常）；结构体/枚举的每个成员用 `//` 说明含义、单位和编码（如 "UTF-16 code units"、"page number"、"UTF-8 text"）。注释必须与实现一致——写前对照对应 `.cpp`，不臆测字段语义。

## 构建与验证

本地构建和 CTest 命令：

```sh
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
```

按变更涉及的格式和工作包选择验证；文档修改至少核对链接、文件路径、能力状态和 `git diff --check`。不要把通过的合成测试、样本对照或本机实验写成完整格式验收。

多步骤任务开始前，用不超过 5 句话说明执行和验证策略；按最小改动实施，只改任务相关内容，并清理本次修改产生的无用代码或内容。需求存在歧义时，列出至少两种合理解释并请求确认；要求相互矛盾时立即停止并说明矛盾。报告异常时说明原因和可行处理建议。完成后按“计划、执行、验证”汇报。

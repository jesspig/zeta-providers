# zeta-providers

**模型提供方**：统一模型提供方层：流式对话接口、libcurl SSE 适配、重试退避、取消语义与 CA 内嵌（mbedTLS 后端）。凭据与出站判定经钩子注入，本仓不保存凭据。

> 状态：初始化阶段，尚无可构建发布物。本仓为独立仓库，由主仓在验收后以 Git submodule 钉版引入组装；执行计划与任务分解以本仓任务文档维护。

## 功能

- 统一流式事件接口与规范化
- SSE 分块解析、重试退避与幂等键面
- 取消双通道（检查点加连接中断）与 TLS 校验

## 非范围

- Agent 循环与工具（下游与主仓）
- 凭据存储与产品策略（经钩子注入）

## 快速开始

首个标签发布前，下游仓库以下列目标方式接入本仓（接口以首个标签冻结的公共头为准）：

```cmake
find_package(zeta-providers REQUIRED)
target_link_libraries(your_target PRIVATE zeta_providers)
```

## 构建与测试

CMake presets 由 bootstrap 任务建立；目标命令如下，建成后以 preset 为准：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

- 跑单个测试：`ctest --test-dir build -R <pattern>`
- 质量门：测试计数棘轮（只增不减、零未登记跳过）、ASan/UBSan 构建常绿。

## 依赖关系

| 关系 | 内容 |
| --- | --- |
| 上游 | zeta-runtime；zeta-security 仅接口钩子 |
| 下游 | zeta-agent-framework、主仓应用层 |
| 第三方 | libcurl、mbedTLS、zlib（均经 Git submodule 按锁定提交引入） |

- 第三方只经 Git submodule 按锁定提交引入，禁止 FetchContent 与构建期下载。
- 许可证红线：GPL、LGPL、AGPL、MPL 一律先找替代、无替代则自研。

## 开发

参与开发（含 AI 智能体）先读本仓 `AGENTS.md`：它规定了命令、风格、测试与不可逾越的边界。

## 许可证

MIT，见 `LICENSE`。版权持有人行待确认后定稿。


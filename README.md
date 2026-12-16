# zeta-providers

**模型提供方**：统一模型提供方层：多协议流式适配、提供方路由、模型目录、重试退避、取消语义与 CA 内嵌（mbedTLS 后端）。凭据与出站判定经钩子注入，本仓不保存凭据。

## 功能

- 多协议适配：`openai-chat`（含 `bedrock-invoke` 兼容网关别名）、
  `openai-responses`、`anthropic-messages`、`google-generate`；
  `resolve_provider_adapter` 按 api 标识解析，未知标识返回错误。
- 统一流式事件：文本、推理、工具调用分片与 done/error 终态；
  stopReason 四态（stop/length/error/aborted），usage 多拼写归一，
  durationMs/responseId 随终态透传；没有终态的流以
  `incomplete_stream/no_completion` 结束。
- 工具调用与历史转换：工具 schema、工具结果与 assistant 工具调用记录在
  各协议间转换；每种协议保持自己的字段形状（如 OpenAI 家族的
  `tool_call_id`、Anthropic 的 `tool_result/tool_use` 块、Google 的
  `functionResponse` 分组、Responses 的 `function_call_output`）。
- SSE 帧解析：任意字节切分；仅以空 LF 行分帧、逐 data 行产出、空载荷
  跳过、EOF 残余帧丢弃；非法 JSON 帧跳过并继续。
- 提供方路由（`ProviderBroker`）：显式 provider > 模型全名 > 前缀 >
  通配 > 由模型推断，整体接 fallback 并去重；`normalize`（经重试包装）
  与 `passthrough` 两种终态策略；onRoute/onPayload/onResponse/
  onProviderStreamEvent 观察钩子；全部未产出时给 `provider_unavailable`。
- 模型目录与分派：内置 provider/model 目录（`catalog_providers`/
  `catalog_models`）、注册表解析（精确 id > 大小写折叠 id > 别名 >
  模型名，重复别名首胜）、base URL 三级解析（显式 > `ZETA_BASE_URL` >
  目录默认）、凭据三级解析（注入钩子 > 显式 > provider 环境变量表/
  `ZETA_API_KEY`）；模型选项装饰（上下文/价格/effort 排序）以注入
  元数据表运行。
- 重试（`with_provider_retry`）：错误分类驱动；仅在尚未产出任何分片前
  重试；`Retry-After` 支持秒数与 HTTP 日期，并受最大退避与 15 分钟全局
  上限钳制；指数退避加抖动；按类别预算与 one-shot 模式；无终态的流不重试。
- 取消：`CancellationToken` 贯穿传输、读取与退避睡眠；中止投影为
  `aborted` 错误分片或 `done(aborted)`。
- Fetch 传输：`FetchTransport` 抽象加 libcurl 实现；逐跳出站判定，
  仅 http/https，默认校验 TLS、可注入 CA 束；重定向逐跳经过判定。
- 凭据与 egress 经注入钩子（形状与安全仓接口对齐，编译期静态断言
  守门）：缺钩子按配置失败关闭，钩子抛异常按结构化错误上报，
  错误文本与日志只含固定文案与数值，永不含凭据/目标/载荷。

## 非范围

- Agent 循环与工具执行（下游与主仓）。
- 凭据存储与产品策略（经钩子注入）。
- 平台特定签名与发布产物（POSIX/macOS 由 CI 验证）。
- 非流式聚合便捷面（调用方以流式接口自行聚合）。

## 快速开始

主消费方式为组装树内链接（上游仓以 submodule 钉版组装）：

```cmake
add_subdirectory(libs/zeta-providers)  # 主仓组装示例路径
target_link_libraries(your_target PRIVATE zeta_providers::zeta_providers)
```

独立安装消费（外部依赖模式，先行安装 curl/mbedtls/zlib 与
zeta-runtime 后以 `-DZETA_PROVIDERS_BUILD_THIRD_PARTY=OFF` 构建
本仓）同样可用：

```cmake
find_package(zeta-providers REQUIRED)
target_link_libraries(your_target PRIVATE zeta_providers::zeta_providers)
```

最小流式调用：

```cpp
using namespace zeta::providers;

auto transport = std::make_shared<CurlFetchTransport>();
ProviderConfig config;
config.provider = "openai";
config.model = "gpt-4o";
config.credential = [](const CredentialRequest&) {
  return std::optional<SecretString>(SecretString("..."));  // 由注入方持有
};
const auto stream_fn = create_provider_stream_fn(config, transport);
if (!stream_fn.ok()) {
  throw std::runtime_error(stream_fn.error().message);
}
AgentStreamRequest request;
AgentMessage message;
message.role = Role::kUser;
message.content = zeta::runtime::Value::string("hello");
request.messages.push_back(std::move(message));
stream_fn.value()(request, [](const AgentStreamChunk& chunk) {
  // 处理文本/推理/工具调用/done/error
  return true;
});
```

需要多提供方回退时改用 `ProviderBroker`：注册各 provider 的
`AgentStreamFn`，设置 routes/fallback，再经 `stream(request, sink)` 消费。

## 构建与测试

先拉取子模块（含 mbedTLS 嵌套子模块）：

```bash
git submodule update --init --recursive
```

CMake presets（Ninja + clang）：

```bash
cmake --preset dev          # Debug + 测试，静态第三方依赖
cmake --build --preset dev
ctest --test-dir build/dev --output-on-failure

cmake --preset release      # Release
cmake --preset asan         # RelWithDebInfo + ASan/UBSan（全量注入，
                            # 测试经 ENVIRONMENT_MODIFICATION 挂 clang
                            # 运行时目录，干净 PATH 亦可跑）
```

- musl 全静态：`musl-static` preset（`cmake/musl-toolchain.cmake`），
  需 POSIX CI 容器提供 musl 工具链，本机 Windows 不跑该 preset。
- 跑单个测试：`ctest --test-dir build/dev -R <pattern>`
- 质量门：测试计数棘轮（`count_gate`，基线只增不减、零跳过登记）、
  ASan/UBSan preset 常绿；SSE 解析面覆盖任意字节切分与 CRLF 行为。
- 测试以可编程 `FetchTransport` 替身注入响应为主；TLS/端到端路径另用
  本机回环替身服务（运行时生成测试 PKI）驱动真实 curl 传输。无真实
  网络、无密钥环境可跑通，不依赖真实提供方。

## 依赖关系

| 关系 | 内容 |
| --- | --- |
| 上游 | zeta-runtime（JSON/日志，submodule 钉版）；zeta-security 仅钩子形状（头对齐，不链接其实现） |
| 下游 | zeta-agent-framework、主仓应用层 |
| 第三方 | libcurl、mbedTLS、zlib（均经 Git submodule 按锁定提交引入） |

锁定钉版（完整提交哈希；标签为选定的当前稳定版，其中 mbedTLS 取
当前稳定 LTS 线 3.6 的最新补丁版 3.6.8（4.x 已移除经典 PK 公开
API，与 curl 的 mbedTLS 后端及本仓测试证书生成不兼容）：

| 依赖 | 标签 | 提交 |
| --- | --- | --- |
| zeta-runtime | develop 钉版 | `9105413aea3909af6672ce6a51893757e05abe85` |
| zeta-security | develop 钉版 | `695d87b9760f10966257539fd5ea8c418fa8aa87` |
| curl/curl | curl-8_24_0 | `e84766b621302deca6061aa5687a24e73bfaabbe` |
| Mbed-TLS/mbedtls | v3.6.8 | `82e69999f91126589a28b70dd75b69fbcabe2711` |
| madler/zlib | v1.4 | `99623ef7097352da7993ba614161fd6a311e046e` |

- 第三方只经 Git submodule 按锁定提交引入，禁止 FetchContent 与构建期下载。
- 许可证红线：GPL、LGPL、AGPL、MPL 一律先找替代、无替代则自研。

## 开发

参与开发（含 AI 智能体）先读本仓 `AGENTS.md`：它规定了命令、风格、测试与不可逾越的边界。

## 许可证

MIT，见 `LICENSE`。版权持有人行待确认后定稿。

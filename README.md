# zeta-providers

**模型提供方**：统一模型提供方层：流式对话接口、libcurl SSE 适配、重试退避、取消语义与 CA 内嵌（mbedTLS 后端）。凭据与出站判定经钩子注入，本仓不保存凭据。

## 功能

- 统一流式事件接口与规范化：`ProviderClient::stream_chat`（事件回调）与 `chat`（聚合）
  输出 `message_start` / `text_delta` / `finish` 规范化事件，原始
  SSE 帧不出本仓（下游不二次解释）。
- SSE 分块解析（任意字节切分）、断线续传：重连携带 `Last-Event-ID`，
  已投递序列号去重，不重不丢序。
- 重试退避：可注入策略（次数/基数/倍率/上限/抖动）与睡眠器；429 遵从
  `Retry-After`；每次逻辑请求登记幂等键（`Idempotency-Key` 头在全部
  尝试中复用），重试不重复计费面以服务端按键去重为准。
- 取消双通道：`CancellationToken` 检查点（每事件投递前）加连接中断
  （curl 进度回调中止传输）加退避睡眠中断；取消后不再启动新回调。
- CA 内嵌与 TLS 校验：默认校验对端，CA 束以字符串字面量编译进库
  （`certs/ca-bundle.pem`，见该目录说明），调用方可注入自有 PEM 束；
  自签等不受信证书被拒且不重试。
- 凭据与 egress 经注入钩子（形状与安全仓接口对齐，编译期静态断言
  守门）：缺钩子按配置失败关闭，钩子抛异常按结构化错误上报，
  错误文本与日志只含固定文案与数值，永不含凭据/目标/载荷。

## 非范围

- Agent 循环与工具（下游与主仓）；工具调用增量帧在本层忽略。
- 凭据存储与产品策略（经钩子注入）；不跟随重定向（3xx 按状态错误
  结构化上报，避免未经 egress 判定的跳转目标）。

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
zeta::providers::ClientOptions options;
options.base_url = "https://provider.example";
options.hooks.credential = [](const zeta::providers::CredentialRequest&) {
  return std::optional<zeta::providers::SecretString>(
      zeta::providers::SecretString("..."));  // 由注入方持有
};
const zeta::providers::ProviderClient client(options);
zeta::providers::ChatRequest request;
request.model = "model-1";
request.messages.push_back(
    zeta::providers::Message{zeta::providers::Role::kUser, "hello", ""});
const auto result = client.stream_chat(
    request, [](const zeta::providers::StreamEvent& event) {
      // handle normalized events
    });
```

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
  ASan/UBSan preset 常绿；解析面含逐字节切分与种子随机分片覆盖。
- 测试全部使用本机回环替身 HTTP/SSE 服务（含 TLS 替身运行时生成
  测试 CA），无密钥环境可跑通，不依赖真实提供方。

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
# 小智 ESP32 固件架构分析

## 1. 项目概览

`xiaozhi-esp32` 是跑在 Espressif 芯片上的 AI 语音助手固件（CMake 工程 `xiaozhi`，`PROJECT_VER` 2.5.3，见 `CMakeLists.txt:12-13`）。它把"唤醒词 → 录音 → 云端 ASR/LLM/TTS → 播放"整条语音链路、板级硬件驱动、LVGL 界面和 MCP 设备控制打包在一个 ESP-IDF 应用里，并用同一份代码适配上百种开发板。

| 维度 | 实际情况 | 依据 |
|---|---|---|
| ESP-IDF | `>=6.0.1`，推荐 `release/v6.1`，不支持 5.x | `main/idf_component.yml:163-164` |
| C++ 标准 | **gnu++23**（工程显式钉死，`std::expected`/`std::variant` 已在用） | `main/CMakeLists.txt:1225-1229` |
| GUI | LVGL `~9.5.0` + `esp_lvgl_port ~2.9.0` | `main/idf_component.yml:81-82` |
| 语音算法 | ESP-SR `==2.4.7`（AFE / WakeNet / MultiNet / VAD） | `main/idf_component.yml:43` |
| 音频编解码 | Opus（`esp_audio_codec ~2.5.0`、`esp_audio_effects ~1.3.0`） | `main/idf_component.yml:29-30` |
| 芯片平台 | ESP32 / C3 / C5 / C6 / S3 / P4 / S31 | `main/Kconfig.projbuild:128-134` |
| 板型规模 | README 声明 138 个板卡目录 / 171 个发布变体；实测 `main/boards` 下 167 个目录含 `config.json` | `README_zh.md` |
| 代码量 | main/ 下 C/C++ 约 11.3 万行：核心 107 文件 1.71 万行，boards 581 文件 9.61 万行 | 实测统计 |

需要留意：C++ 标准不是 C++17。`main/CMakeLists.txt` 把 `main` 组件单独固定在 gnu++23，避免随 IDF 6 的默认方言漂移；`std::expected`（`main/mcp_server.h:58`）也要求 C++23。

## 2. 目录结构与模块职责

| 路径 | 职责 | 关键入口 |
|---|---|---|
| `main/main.cc` | `app_main`：NVS 初始化后启动 Application | `main/main.cc:14` |
| `main/application.{h,cc}` | 应用总控：主事件循环、状态机驱动、协议装配、激活/升级、通知播放 | `main/application.cc:186` |
| `main/device_state.h`、`main/device_state_machine.{h,cc}` | 状态枚举与合法转移校验 | `main/device_state_machine.cc:35` |
| `main/audio/` | 音频服务、AFE/Lite 引擎、唤醒词、codec 驱动、OGG demuxer、调试器 | `main/audio/audio_service.cc:48` |
| `main/protocols/` | `Protocol` 抽象 + WebSocket / MQTT+UDP 两套实现、glyph 负载解析 | `main/protocols/protocol.h:43` |
| `main/mcp_server.{h,cc}` | 设备端 MCP 服务器（JSON-RPC 2.0 over 现有链路） | `main/mcp_server.cc:393` |
| `main/boards/common/` | Board 基类、WiFi/4G/双网/以太网板、按键、LED、电池、休眠、摄像头 | `main/boards/common/board.h:49` |
| `main/boards/<厂商>/<板>/` | 单板引脚、codec、显示、按键、私有 MCP 工具（约 9.6 万行） | 见第 8 节 |
| `main/display/` | `Display` 抽象、OLED、LVGL(LCD/SPI/RGB/MIPI)、Emote、字体/表情/JPEG | `main/display/display.h:38` |
| `main/led/` | 单灯、GPIO 灯、环形灯带 | `main/led/led.h` |
| `main/notify/` | 在线通知播放器（音频 URL + 字幕时间轴） | `main/notify/notify_player.cc` |
| `main/assets/`、`main/assets.cc` | 多语言 `language.json`、提示音 `.ogg`、生成的 `lang_config.h`；assets 分区 mmap 与 `index.json` 应用 | `main/CMakeLists.txt:1105-1106`、`main/assets.cc:258` |
| `main/ota.{h,cc}` | 版本检查、设备激活、固件升级、服务器配置下发 | `main/ota.cc:87` |
| `main/settings.{h,cc}` | NVS 键值封装（按 namespace 隔离） | `main/settings.cc:8` |
| `main/system_info.{h,cc}` | MAC / Flash / 堆 / 任务信息、User-Agent | `main/system_info.cc:53` |
| `main/Kconfig.projbuild` | 板型、语言、唤醒词、AEC、显示风格、相机等全部编译期开关 | `main/Kconfig.projbuild:126` |

`main/` 采用"核心与板级强分离"结构：通用逻辑全部在顶层目录，硬件差异只在 `boards/` 内，`main/CMakeLists.txt:999-1003` 用 GLOB 把选中板目录下的 `*.cc/*.c` 自动并入构建。

## 3. 启动流程

| 步骤 | 函数/动作 | 位置 | 说明 |
|---|---|---|---|
| 1 | `app_main` → `nvs_flash_init` | `main/main.cc:14-23` | NVS 损坏则擦除重建 |
| 2 | `Application::GetInstance()` | `main/application.h:49-52` | 函数内 static 单例 |
| 3 | `Application::Initialize()` | `main/application.cc:66` | 全局初始化入口 |
| 4 | `Board::GetInstance()` → `create_board()` | `main/boards/common/board.h:62-65` | 由板级 `DECLARE_BOARD` 提供工厂函数 |
| 5 | `Board::Board()` | `main/boards/common/board.cc:14-22` | 从 NVS `board` 读 UUID，无则生成 UUID v4 |
| 6 | 板级构造（面包板为例） | `main/boards/bread-compact-wifi/compact_wifi_board.cc:156-165` | I2C → SSD1306 → 按键回调 → `InitializeTools()` |
| 7 | `SetDeviceState(kDeviceStateStarting)` | `main/application.cc:68` | 进入启动态 |
| 8 | `display->SetupUI()` | `main/application.cc:72` | 必须在 display 就绪后建控件 |
| 9 | `audio_service_.Initialize()` / `Start()` | `main/application.cc:78-79` | 打开 codec，创建采集/播放/编解码任务 |
| 10 | `McpServer::AddCommonTools/AddUserOnlyTools/LogToolInventory` | `main/application.cc:110-117` | 注册内置工具并打印清单 |
| 11 | `board.SetNetworkEventCallback(...)` | `main/application.cc:120-177` | 网络事件映射为 UI 提示 + 事件位 |
| 12 | `board.StartNetwork()` | `main/application.cc:180` | 异步联网，不阻塞 |
| 13 | `Application::Run()` | `main/application.cc:186-301` | 主任务优先级提到 10，`xEventGroupWaitBits` 死循环 |
| 14 | `WifiBoard::StartNetwork` → `TryWifiConnect` | `main/boards/common/wifi_board.cc:52,100-115` | 有 SSID 则连（60 s 超时），否则进配网模式 |
| 15 | `NetworkEvent::Connected` → `MAIN_EVENT_NETWORK_CONNECTED` | `main/application.cc:141-147` | |
| 16 | `HandleNetworkConnectedEvent` | `main/application.cc:303-328` | 置 `Activating`，创建 `activation` 任务（栈 8 KB） |
| 17 | `ActivationTask` | `main/application.cc:383-398` | `CheckAssetsVersion` → `CheckNewVersion` → `InitializeProtocol` |
| 18 | `HandleActivationDoneEvent` | `main/application.cc:347-381` | 置 `Idle`、释放 OTA 对象、切低功耗档、播成功音 |
| 19 | `HandleStateChangedEvent(idle)` | `main/application.cc:1032-1046` | 状态栏 standby、neutral 表情、清聊天区、开唤醒词检测 → 待机 |

关键点：`Run()` 只做事件分发，任何耗时动作（联网、激活、升级、MCP 工具调用）都通过 `Schedule()` 或独立任务完成；跨任务改状态一律走事件位。

## 4. 设备状态机

状态定义在 `main/device_state.h:4-17`，共 12 个：`unknown / starting / wifi_configuring / idle / connecting / listening / speaking / notifying / upgrading / activating / audio_testing / fatal_error`。

合法转移表来自 `DeviceStateMachine::IsValidTransition()`（`main/device_state_machine.cc:35-107`）：

| From | 允许到达 | 典型场景 |
|---|---|---|
| unknown | starting | 上电 |
| starting | wifi_configuring、activating | 无 SSID 进配网 / 联网成功开始激活 |
| wifi_configuring | activating、audio_testing | 配网完成 / 按键试听 |
| audio_testing | wifi_configuring | 试听结束 |
| activating | upgrading、idle、wifi_configuring | 有新固件 / 激活完成 / 出错退回配网 |
| upgrading | idle、activating | 升级失败 / 继续激活 |
| idle | connecting、listening、speaking、notifying、activating、upgrading、wifi_configuring | 待机可被多种事件打断 |
| connecting | idle、listening | 通道打开失败 / 成功 |
| listening | speaking、idle | 收到 TTS / 停止监听 |
| speaking | listening、idle | TTS 结束（自动模式回听 / 手动模式回待机） |
| notifying | idle | 通知播完或被唤醒词打断 |
| fatal_error | 无 | 终态，不可恢复 |

规则细节：同状态转移视为 no-op 并返回 true；非法转移只打 `"Invalid state transition"` 警告并返回 false（`main/device_state_machine.cc:113-136`）；监听器在 `TransitionTo()` 的调用者上下文同步执行（`:153-166`）。

**所有状态变更必须走 `Application::SetDeviceState()`**（`main/application.cc:64`，实现就是一行转发到 `state_machine_.TransitionTo()`）。原因有两条：① 只有这条路径会做合法性校验，绕过它等于放弃状态图约束；② 只有它触发的转移会 `NotifyStateChange`，`Application` 在 `Initialize()` 里注册的监听器才能置位 `MAIN_EVENT_STATE_CHANGED`（`main/application.cc:102-104`），进而由 `HandleStateChangedEvent()` 统一刷新显示、LED 和语音处理开关（`main/application.cc:1020-1094`）。按键、网络回调、MCP 工具等跨任务调用必须先 `Application::Schedule()` 投递到主任务再改状态。

## 5. 音频链路

两条流水线（`main/audio/audio_service.h:28-38` 的注释即设计说明）：

- 上行：麦克风 → codec(I2S/PDM) → 16 kHz 重采样 → `AudioEngine`(AFE/Lite) → encode queue → Opus 编码 → send queue → `Protocol::SendAudio`
- 下行：`Protocol::OnIncomingAudio` → decode queue → Opus 解码 → 重采样 → playback queue → codec 输出

| 参数 | 值 | 依据 |
|---|---|---|
| 上行采样率 | 16000 Hz；板级输入非 16 k 时用 `esp_ae_rate_cvt` 转换 | `main/audio/audio_service.cc:73-80,202-219` |
| 采集粒度 | 每次 160 sample = 10 ms | `main/audio/audio_service.cc:311` |
| AFE 喂入帧 | `get_feed_chunksize()`，按 `input_channels` 交错 | `main/audio/engines/afe_audio_engine.cc:272-276` |
| AEC | 仅当 codec 有播放参考通道；`AEC_MODE_FD_LOW_COST` + `AEC_NLP_LEVEL_VERYAGGR` | `:133-135` |
| NS | 关闭（工程不提供 NSNet 模型） | `:136` |
| VAD | `VAD_MODE_0`，`vad_min_noise_ms=100` | `:137-139` |
| WakeNet | 最多两个 wakenet 模型同时生效 | `:143-183` |
| 上行 Opus | 16 kHz / mono / **60 ms** / DTX on / VBR on / complexity 0 / FEC off | `main/audio/audio_service.h:40,67-80` |
| 输出帧 | 60 ms = 960 sample（16 kHz 域） | `main/audio/engines/afe_audio_engine.cc:63` |
| 下行解码 | 采样率与帧长取自服务器 hello 的 `AudioStreamPacket`，变化时重建解码器 | `main/audio/audio_service.cc:532-567` |
| 下行重采样 | decoder rate ≠ codec output rate 时启用 `output_resampler_` | `:552-566` |
| 队列深度 | 解码 20 包、发送 40 包、encode/playback 各 2 | `main/audio/audio_service.h:41-44` |
| 空闲省电 | 15 s 无输入/输出即关闭 codec | `main/audio/audio_service.h:48`、`audio_service.cc:837-857` |

| 任务 | 优先级 | 职责 | 依据 |
|---|---|---|---|
| `audio_input` | 8 | 读 codec、重采样、喂 engine | `main/audio/audio_service.cc:127-133` |
| `audio_output` | 4 | 取 playback queue、写 codec | `:136-142` |
| `opus_codec` | 2 | 单任务内做编解码，队列满丢最旧帧而非阻塞 | `:164-170,569-607` |
| `audio_afe` | 3 | AFE feed/fetch 循环，栈放 PSRAM | `main/audio/engines/afe_audio_engine.cc:228-235` |

引擎按芯片二选一：S3/P4/S31 编 `afe_audio_engine.cc` + `custom_wake_word.cc` + `wake_word_audio_cache.cc`，其余编 `lite_audio_engine.cc` + `esp_wake_word.cc`（`main/CMakeLists.txt:1006-1013`）。codec 驱动含 ES8311/ES8374/ES8388/ES8389、ES7210+AW88298 组合（`box_audio_codec`）、以及无外置 codec 的 `NoAudioCodec{Duplex,Simplex,SimplexPdm}`。

## 6. 通信协议

| 维度 | WebSocket | MQTT + UDP |
|---|---|---|
| 实现类 | `WebsocketProtocol` | `MqttProtocol` |
| 控制通道 | WebSocket 文本帧 | MQTT publish/subscribe |
| 音频通道 | WebSocket 二进制帧 | 独立 UDP + AES-CTR 加密 |
| 选择依据 | OTA 下发 `websocket` 段 | OTA 下发 `mqtt` 段（优先） |
| 握手 | 设 `Authorization`/`Protocol-Version`/`Device-Id`/`Client-Id` 头后 Connect | 连 broker（默认端口 8883）后 publish |
| hello transport | `"websocket"` | `"udp"` |
| 音频封装 | 纯 Opus / `BinaryProtocol2` / `BinaryProtocol3` | 16 字节头 + 密文 |
| 关闭 | 直接断连 | 先发 `goodbye` 再断 UDP |
| 超时 | 120 s 无数据判死 | 同左 |

协议选择在 `InitializeProtocol()`：`ota_->HasMqttConfig()` → MQTT，否则 `HasWebsocketConfig()` → WebSocket，两者都无则回退 MQTT（`main/application.cc:556-570`）。

握手（WS）：读 NVS `websocket` 的 `url`/`token`/`version`（`main/protocols/websocket_protocol.cc:79-87`）→ 发 `hello`（`GetHelloMessage` `:210-234`，含 `features{mcp,aec,glyph_push}`、`text_font`、`audio_params`）→ 10 s 内等 server hello（`:194-201`）→ `ParseServerHello` 取 `session_id` 与采样率（`:236-266`）。
握手（MQTT）：读 NVS `mqtt` 的 `endpoint`/`client_id`/`username`/`password`/`keepalive`(240)/`publish_topic`（`main/protocols/mqtt_protocol.cc:80-86`）→ 发 hello → server hello 返回 `udp.server/port/key/nonce`（16 字节 AES 密钥 + 16 字节 nonce，走 PSA Crypto 导入）→ 建 UDP（`:413-503`）。

设备 → 服务器 JSON：

| type | 关键字段 | 依据 |
|---|---|---|
| `hello` | version、transport、features、text_font、audio_params | `websocket_protocol.cc:210`、`mqtt_protocol.cc:387`、`protocol.cc:8-24` |
| `listen` | `state`=start/stop/detect、`mode`=auto/manual/realtime、`text` | `main/protocols/protocol.cc:75-100` |
| `abort` | `reason`=wake_word_detected | `protocol.cc:66-73` |
| `mcp` | `payload` = JSON-RPC 2.0 | `protocol.cc:102-106` |
| `goodbye` | 仅 MQTT，关闭会话 | `mqtt_protocol.cc:261-267` |

服务器 → 设备 JSON（实际解析分支在 `main/application.cc:604-748`）：

| type | 关键字段 | 设备行为 | 行号 |
|---|---|---|---|
| `hello` | transport、session_id、audio_params、`udp` | 记录会话与音频参数 | `websocket_protocol.cc:236` / `mqtt_protocol.cc:413` |
| `tts` | `state`=start/stop/sentence_start、text | 切 `speaking` / 回 `listening` / 显示字幕 | `application.cc:644-679` |
| `stt` | text | 显示用户语句 | `:680-694` |
| `llm` | emotion | 切换表情 | `:695-701` |
| `mcp` | payload | 交给 `McpServer::ParseMessage` | `:702-706` |
| `system` | command=reboot | 重启 | `:707-717` |
| `alert` | status/message/emotion | 弹窗 + 提示音 | `:718-727` |
| `notify` | audio_url、subtitles[] | 在线通知播放 | `:611-643` |
| `custom` | payload | 仅 `CONFIG_RECEIVE_CUSTOM_MESSAGE` 时 | `:728-744` |

## 7. MCP 设备控制

注册是运行期方法调用，**没有** `DECLARE_TOOL` 之类的宏：

- `McpServer::GetInstance().AddTool(name, description, PropertyList{...}, callback)`（`main/mcp_server.h:439-440`）
- `AddUserOnlyTool(...)`：工具带 `user_only` 标记，`tools/list` 默认不下发给模型，只有 `params.withUserTools=true` 才返回（`main/mcp_server.h:441-442`、`main/mcp_server.cc:450-453`）
- 对象式 `AddTool(std::unique_ptr<McpTool>)`（`main/mcp_server.cc:340-351`），同名工具直接拒绝并打 WARN

回调签名：`ToolResult = std::expected<ReturnValue, std::string>`，`ReturnValue = std::variant<bool,int,std::string,cJSON*,ImageContent*>`（`main/mcp_server.h:57-59`）。成功 `return true` 或返回值；失败 `return std::unexpected("原因")`，框架包成 `isError`。

传输格式：外层 `{"session_id":..., "type":"mcp", "payload":{...}}`（`main/protocols/protocol.cc:102-106`），payload 是标准 JSON-RPC 2.0：

| method | 行为 | 依据 |
|---|---|---|
| `initialize` | 回 `protocolVersion:"2024-11-05"`、`capabilities.tools`、`serverInfo{BOARD_NAME, version}`；并解析 `params.capabilities.vision` 给相机设解释地址 | `main/mcp_server.cc:428-441`、`:374-391` |
| `tools/list` | 按 8000 字节上限分页，返回 `tools[]` + `nextCursor` | `:442-455`、`:527-584` |
| `tools/call` | 校验参数类型/范围/必填后 `Application::Schedule` 到主任务执行 | `:456-475`、`:586-648` |
| `notifications/*` | 直接忽略 | `:410-412` |
| 未知方法 | 回 `-32601`；参数错误 `-32602`；执行错误 `-32603` | `:476-479`、`:522-525` |

内置工具清单（`main/mcp_server.cc:28-327`）：

| 工具名 | 可见性 | 作用 |
|---|---|---|
| `self.get_device_status` | 模型 | 音量/亮度/主题/电池/网络/温度实时状态 |
| `self.audio_speaker.set_volume` | 模型 | 音量 0–100 |
| `self.screen.set_brightness` | 模型 | 背光 0–100（有背光才注册） |
| `self.screen.set_theme` | 模型 | `light` / `dark` |
| `self.camera.take_photo` | 模型 | 拍照并做视觉问答（有相机才注册） |
| `self.get_system_info` | 仅用户 | 系统信息 JSON |
| `self.reboot` | 仅用户 | 重启 |
| `self.upgrade_firmware` | 仅用户 | 按 URL 升级 |
| `self.screen.get_info` | 仅用户 | 宽高与是否单色 |
| `self.screen.snapshot` | 仅用户 | 截图 JPEG 并 multipart 上传 |
| `self.screen.preview_image` | 仅用户 | 下载图片并显示 |
| `self.assets.set_download_url` | 仅用户 | 写 assets 下载地址到 NVS |

扩展方式：板级在 `InitializeTools()` 里继续 `AddTool`，例如 `self.system.reconfigure_wifi`（多块板）、`self.led_strip.*`、`self.otto.*`、`self.dog.*`；公共件 `PressToTalkMcpTool` 提供 `self.set_press_to_talk`（`main/boards/common/press_to_talk_mcp_tool.cc:15-22`）。云端无需预置 schema，只需 hello 里 `features.mcp=true`，随后走 `initialize → tools/list → tools/call`。命名惯例 `self.<模块>.<动作>`，内置工具被刻意放在列表最前以命中服务端 prompt cache（`main/mcp_server.cc:29-34`）。

## 8. 板级抽象

`Board` 接口（`main/boards/common/board.h:49-85`）：

| 成员 | 必需 | 说明 |
|---|---|---|
| `GetBoardType()` | 纯虚 | `"wifi"` / `"ml307"` 等，MQTT 据此决定是否做 DNS 预解析 |
| `GetAudioCodec()` | 纯虚 | 板级 codec 单例 |
| `GetNetwork()` / `StartNetwork()` | 纯虚 | 网络后端（EspNetwork / ML307 / NT26 / Ethernet） |
| `GetNetworkStateIcon()` | 纯虚 | 状态栏图标（Material Symbols 字符串） |
| `SetPowerSaveLevel()` | 纯虚 | LOW_POWER / BALANCED / PERFORMANCE |
| `GetBoardJson()` / `GetDeviceStatusJson()` | 纯虚 | 上报 OTA 与 MCP 的板级信息 |
| `GetDisplay()` / `GetLed()` / `GetBacklight()` / `GetCamera()` | 可覆写 | 缺省返回 `NoDisplay` / `NoLed` / `nullptr` |
| `GetBatteryLevel()` / `GetTemperature()` | 可覆写 | 缺省 `false` |
| `SetNetworkEventCallback()` | 可覆写 | 统一网络事件回调 |
| `GetUuid()` | 可覆写 | NVS 持久化的 UUID v4（`board.cc:14-22`） |

`DECLARE_BOARD(CLASS)` 只做一件事：定义 `void* create_board() { return new CLASS(); }`（`main/boards/common/board.h:87-90`），供 `Board::GetInstance()` 首次调用时构造。一个板子目录的完整要素：

| 文件 | 必需 | 内容 |
|---|---|---|
| `config.h` | 是 | 采样率、I2S/PDM 引脚、按键、屏幕尺寸/镜像、私有常量 |
| `config.json` | 是 | `type`、`target`、`builds[]`（变体名 + `sdkconfig_append`），可选 `manufacturer`/`preview` |
| `<board>.cc` | 是 | 继承 `WifiBoard`/`Ml307Board`/`DualNetworkBoard`，文件末尾 `DECLARE_BOARD(...)` |
| 辅助 `.cc`/`.h` | 否 | 私有 codec、触摸、电机、MCP 工具（GLOB 自动收，`main/CMakeLists.txt:999-1003`） |
| `README.md` | 否 | 接线与差异说明 |

选择链：

| 环节 | 动作 | 依据 |
|---|---|---|
| `config.json` | 声明 `type`（板目录名）、`target`、`builds[]` | `main/boards/bread-compact-wifi/config.json` |
| `scripts/build.py` | `_resolve_board_config()` 把板目录名映射到 `CONFIG_BOARD_TYPE_*`；`_configure_build()` 把 `sdkconfig_append` 写成 `build/xiaozhi-build.sdkconfig.defaults` 片段，再 `idf.py -DIDF_TARGET=... -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;<fragment>" -DBOARD_NAME=... reconfigure` | `scripts/build.py:1209-1272`、`:1421-1454` |
| `Kconfig.projbuild` | `choice BOARD_TYPE` 生效，`CONFIG_BOARD_TYPE_xxx=y` 落入 sdkconfig | `main/Kconfig.projbuild:126-682` |
| `main/CMakeLists.txt` | 按 `CONFIG_BOARD_TYPE_*` 设 `BOARD_DIR`、`BUILTIN_TEXT_FONT`、`BUILTIN_ICON_FONT`、`DEFAULT_EMOJI_COLLECTION`；未定义 `BOARD_DIR` 直接 FATAL_ERROR；读取 `config.json` 的 type/manufacturer 作为上报身份；GLOB 板级源码；注入 `BOARD_TYPE/BOARD_NAME/BOARD_MANUFACTURER/TEXT_FONT_SIZE/TEXT_FONT_BPP` 宏 | `main/CMakeLists.txt:94-963,965-997,999-1003,1248-1253` |
| 板级源码 | `create_board()` 返回板类实例 | `DECLARE_BOARD` |

实例 `main/boards/bread-compact-wifi/compact_wifi_board.cc`：继承 `WifiBoard`，构造函数依次建 I2C 总线、装 SSD1306/SH1106 面板、用 `OledDisplay` 包装（`:35-101`）；挂 4 个按键——boot 点击切换聊天/进配网、touch 按下说话松开停止、音量 ±（`:103-148`）；`InitializeTools()` 注册灯控（`:151-153`）；`GetAudioCodec()` 返回 `NoAudioCodecSimplex` 或 `Duplex`（`:172-181`）；末尾 `DECLARE_BOARD(CompactWifiBoard)`（`:188`）。

## 9. 显示与资源

显示层继承关系：

| 类 | 说明 | 依据 |
|---|---|---|
| `Display` | 抽象基类：状态栏、通知、表情、聊天消息、glyph、`Lock/Unlock` | `main/display/display.h:38-108` |
| `NoDisplay` | 无屏板占位实现 | `main/display/display.h:134-138` |
| `LvglDisplay` | LVGL 通用实现，持有 `DynamicGlyphCache` 与通知定时器 | `main/display/lvgl_display/lvgl_display.cc:20-45` |
| `LcdDisplay` → `SpiLcdDisplay`/`RgbLcdDisplay`/`MipiLcdDisplay` | 彩色屏三种接入方式 | `main/display/lcd_display.h` |
| `OledDisplay` | 单色 128×32 / 128×64，内置 Noto 字体 + Material Symbols + emoji 字体 | `main/display/oled_display.cc:23-103` |
| `EmoteDisplay` | `CONFIG_USE_EMOTE_MESSAGE_STYLE` 下的表情动画面板，此时不定义 `HAVE_LVGL` | `main/display/display.h:7-10`、`main/display/emote_display.h` |

`DisplayLockGuard`（`display.h:110-132`）是所有 LVGL 操作的统一加锁方式；动态字形通过 `AddTextGlyphs()` 落到 `DynamicGlyphCache` 并设为字体 fallback（`lvgl_display.cc:78-107`）。

assets 分区机制（分区名固定 `assets`，`main/assets.cc:20`）：

- 布局：12 字节头（文件数、校验和、数据长度）+ 文件表（每项 32 字节名 + size + offset）+ 数据；每个资源前 2 字节 `ZZ` magic（`main/assets.cc:22-28,160-256`）。
- 启动时校验和不符判无效、退回内置字体（`:205-215`）；mmap 前检查空闲 MMU 页（`:184-193`），ESP32-C3 因此只能用更小的 assets 表。
- `index.json` 支持键：`version`（>1 拒绝）、`srmodels`、`text_font`、`text_font_meta{charset,size,bpp,bundle}`、`emoji_collection[]`、`skin.light/dark{text_color,background_color,background_image}`、`hide_subtitle`（`:272-435`）。
- 唤醒模型：`index.json` 的 `srmodels` 指向 srmodels.bin，`srmodel_load` 后交给 `AudioService::SetModelsList`（`:90-138`）；AFE 初始化时再用 `esp_srmodel_filter` 分出 WakeNet / MultiNet / VAD 模型（`main/audio/engines/afe_audio_engine.cc:66-125`）。
- 三套烧写策略由 Kconfig 选择：默认 assets（`scripts/build_default_assets.py` 现场生成）、自定义 assets 文件、Emote 资源包（`main/Kconfig.projbuild:9-34`、`main/CMakeLists.txt:1541-1573`）。

## 10. 构建与烧录

默认 16 MB flash + v2 分区表（`sdkconfig.defaults`：`CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`、`CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions/v2/16m.csv"`、`CONFIG_PARTITION_TABLE_OFFSET=0x8000`）：

| 分区 | Type/SubType | Offset | Size |
|---|---|---|---|
| `nvs` | data/nvs | 0x9000 | 0x4000（16 KB） |
| `otadata` | data/ota | 0xd000 | 0x2000（8 KB） |
| `phy_init` | data/phy | 0xf000 | 0x1000（4 KB） |
| `ota_0` | app/ota_0 | 0x20000 | 0x3f0000（≈3.94 MB） |
| `ota_1` | app/ota_1 | 0x410000 | 0x3f0000 |
| `assets` | data/spiffs | 0x800000 | 8 MB |

其他规格：`partitions/v2/8m.csv`（3 M+3 M+2 M）、`32m.csv`（4 M+4 M+16 M）、`16m_c3.csv`（assets 仅 4 M，受 C3 mmap 页数限制）；v1 表没有 assets，用 960 KB 的 `model` 分区（`partitions/v1/16m.csv`），两代差异见 `partitions/v2/README.md`。

`scripts/build.py` 用法（`scripts/build.py:1748-1805`）：

```bash
python scripts/build.py --list-boards [--json]        # 列出全部板型与变体
python scripts/build.py <board> --name <变体>          # 编译单个变体
python scripts/build.py all                           # 全量构建
# 常用开关：--language zh-CN --wake-word nihaoxiaozhi|hiesp|disabled|<model>
#          --build-options-json '{...}'  --zip  --select-changed
```

产物（`build/`）：

| 文件 | 说明 |
|---|---|
| `xiaozhi.bin` | 应用镜像（单个 OTA 槽） |
| `merged-binary.bin` | bootloader + 分区表 + app + assets 合并镜像，量产直接写 0x0 |
| `generated_assets.bin` | 本次配置生成的 assets 数据 |
| `ota_data_initial.bin` | 初始 otadata |
| `releases/v{版本}_{变体名}.zip` | 仅 `--zip` 生成（`scripts/build.py:86-97`） |

与常规 ESP-IDF 工程不同的一点：`idf.py flash` 时 assets 分区由 CMake 的 `esptool_py_flash_to_partition(flash "assets" ...)` 自动烧写（`main/CMakeLists.txt:1548`），assets 不走组件、走独立分区。

## 11. 扩展点指南

**① 新增一个板型**

1. 建目录 `main/boards/<厂商>/<板名>/`，写 `config.h`（采样率、引脚、屏幕参数）与 `config.json`（`type`/`target`/`builds`）。
2. `main/Kconfig.projbuild` 的 `choice BOARD_TYPE` 内加 `config BOARD_TYPE_<NAME>`，用 `depends on IDF_TARGET_xxx` 限定芯片。
3. `main/CMakeLists.txt` 加 `elseif(CONFIG_BOARD_TYPE_<NAME>)` 分支：设 `BOARD_DIR`、`BUILTIN_TEXT_FONT`、`BUILTIN_ICON_FONT`，按需设 `DEFAULT_EMOJI_COLLECTION`、`EMOTE_RESOLUTION`。
4. 写 `<board>.cc`：继承 `WifiBoard`（或 `Ml307Board`/`DualNetworkBoard`/`EthernetBoard`），构造里初始化显示/按键/音频，实现 `GetAudioCodec()`、`GetDisplay()`、`GetLed()`、`GetBoardJson()`、`SetPowerSaveLevel()`、`GetNetworkStateIcon()`；需要设备控制就在 `InitializeTools()` 里加 MCP 工具；文件末尾 `DECLARE_BOARD(<类名>)`。
5. 命名约束：`BOARD_TYPE`/`BOARD_NAME` 只允许小写字母、数字、`.`、`-`，否则 CMake 直接报错（`main/CMakeLists.txt:993-997,1236-1240`）。
6. 自检：`python scripts/build.py --list-boards | grep <板名>`，再 `python scripts/build.py <板名> --name <变体>`。

**② 新增一个 MCP 工具**

```cpp
McpServer::GetInstance().AddTool(
    "self.lamp.set_brightness",
    "设置台灯亮度，0 表示关闭。",
    PropertyList({Property("brightness", kPropertyTypeInteger, 0, 100)}),
    [](const PropertyList& p) -> ReturnValue {
        LampController::SetBrightness(p["brightness"].value<int>());
        return true;
    });
```

要点：想对模型隐藏、只让用户显式调用就改用 `AddUserOnlyTool`；失败用 `return std::unexpected("原因")`；回调在主任务执行（`main/mcp_server.cc:638`），不要在里面做秒级阻塞；工具名必须唯一，重复注册只打 WARN；注册点放在 `Application::Initialize()` 之后（板级 `InitializeTools()` 是标准位置）；工具变多时注意 `tools/list` 的 8000 字节分页与 `LogToolInventory()` 打印的计数。

**③ 更换服务器地址**

| 目标 | 改法 |
|---|---|
| OTA / 激活地址 | menuconfig `Xiaozhi Assistant → Default OTA URL`（`CONFIG_OTA_URL`，默认 `https://api.tenclass.net/xiaozhi/ota/`，`main/Kconfig.projbuild:3-7`）；或运行时写 NVS 命名空间 `wifi` 的 `ota_url`（`main/ota.cc:56-63`） |
| WebSocket 服务 | OTA 响应的 `websocket` 段被写入 NVS 命名空间 `websocket`（`url`/`token`/`version`），启动时读取（`main/ota.cc:180-199`、`main/protocols/websocket_protocol.cc:79-87`） |
| MQTT/UDP 服务 | OTA 响应的 `mqtt` 段写入 NVS 命名空间 `mqtt`（`endpoint`/`client_id`/`username`/`password`/`publish_topic`/`keepalive`）；`endpoint` 形如 `host:port`，缺省端口 8883（`main/protocols/mqtt_protocol.cc:80-86,151-169`） |
| 生效方式 | 改完调用 `Reboot()`；OTA 段每次启动都会重新下发，手改的 NVS 会被覆盖 |

## 12. 关键文件索引

| 文件路径 | 一句话职责 |
|---|---|
| `main/main.cc` | `app_main`：NVS 初始化 → `Application::Initialize()` → `Run()` |
| `main/application.h` | 应用单例、15 个 `MAIN_EVENT_*` 事件位、公开 API 声明 |
| `main/application.cc` | 主事件循环；协议装配、激活/升级、状态副作用、通知播放 |
| `main/device_state_machine.cc` | 合法状态转移表与 `TransitionTo`/`NotifyStateChange` |
| `main/boards/common/board.h` | `Board` 抽象接口、`DECLARE_BOARD`、`NetworkEvent`/`PowerSaveLevel` |
| `main/boards/common/wifi_board.cc` | WiFi 连接与配网模式、板级 JSON、功耗档位 |
| `main/boards/bread-compact-wifi/compact_wifi_board.cc` | 面包板完整实例：I2C + SSD1306 + 按键 + `NoAudioCodec` |
| `main/audio/audio_service.h` | 音频服务接口、Opus 帧长/队列深度/编码参数宏 |
| `main/audio/audio_service.cc` | 三任务音频流水线：采集→编码→发送、接收→解码→播放 |
| `main/audio/audio_engine.h` | `AudioEngine` 抽象（AFE 与 Lite 的共同接口） |
| `main/audio/engines/afe_audio_engine.cc` | ESP-SR AFE：AEC/VAD/WakeNet/MultiNet 配置与 fetch 循环 |
| `main/audio/codecs/no_audio_codec.h` | 无外置 codec 的 I2S/PDM 直连实现（Duplex/Simplex/Pdm） |
| `main/audio/wake_words/custom_wake_word.cc` | MultiNet 自定义唤醒词（含唤醒音频回传编码） |
| `main/protocols/protocol.h` | `Protocol` 抽象、`AudioStreamPacket`、`BinaryProtocol2/3`、`ListeningMode` |
| `main/protocols/protocol.cc` | 通用 JSON 下发（hello/listen/abort/mcp）与 120 s 超时判定 |
| `main/protocols/websocket_protocol.cc` | WS 握手、hello 交换、二进制帧收发 |
| `main/protocols/mqtt_protocol.cc` | MQTT 控制 + UDP 音频（AES-CTR）与密钥协商 |
| `main/mcp_server.h` | `McpTool`/`Property`/`McpServer`、`ReturnValue` 与 `ToolResult` 定义 |
| `main/mcp_server.cc` | JSON-RPC 分发、内置工具注册、参数校验、分页 |
| `main/assets.cc` | assets 分区 mmap/校验、`index.json` 应用、srmodels 加载、下载 |
| `main/ota.cc` | 版本检查、设备激活（eFuse HMAC）、固件升级、服务器配置落 NVS |
| `main/display/display.h` | `Display` 抽象与 `DisplayLockGuard` |
| `main/display/lvgl_display/lvgl_display.cc` | LVGL 显示基类、动态 glyph 缓存、字体热替换 |
| `main/Kconfig.projbuild` | 全部编译期开关：板型、语言、唤醒词、AEC、显示风格、相机 |
| `scripts/build.py` | 板型解析、sdkconfig 片段生成、编译与打包自动化 |

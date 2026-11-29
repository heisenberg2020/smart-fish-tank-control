# 小智固件架构速通（v2.5.3 / ESP-IDF 6.1）

> 面向"想尽快抓住本质"的读者。所有行号基于当前仓库。
> 配套：`docs/aquarium-roadmap.md`（我们的分阶段改动）、`docs/aquarium-mcp.md`（MCP 工具写法）

## 0. 一句话本质

这台设备只做三件事：

1. **双向音频流**：麦克风 PCM → Opus → 服务器；服务器 Opus → PCM → 喇叭
2. **状态机**：idle / listening / speaking …… 决定"什么时候开麦、什么时候闭嘴"
3. **工具表**：把设备能力（灯、音量、加湿器）以 MCP 工具形式报给服务器，由云端大模型调用

板级代码（`boards/`）只负责第三件事的"落到哪个引脚"，以及音频/显示/网络的硬件适配。
**理解了这三件事，剩下的都是细节。**

## 1. 代码地图

| 位置 | 行数 | 职责 |
|---|---|---|
| `main/main.cc` | 29 | 入口：NVS 初始化 → `Application::Initialize()` → `Run()` |
| `main/application.cc` | 1296 | **核心**：启动、事件循环、状态迁移、协议回调、OTA |
| `main/device_state_machine.cc` | 166 | 12 个状态 + 迁移白名单 |
| `main/audio/audio_service.cc` | 800 | 音频管线：采集/编码/解码/播放 4 个任务 |
| `main/audio/engines/afe_audio_engine.cc` | 584 | esp-sr AFE：唤醒词、VAD、AEC |
| `main/protocols/websocket_protocol.cc` | 266 | WebSocket 传输 + hello 握手 |
| `main/protocols/mqtt_protocol.cc` | 511 | MQTT 信令 + UDP 音频（4G 板常用） |
| `main/mcp_server.cc` | 579 | MCP JSON-RPC + 工具注册/调用 |
| `main/boards/common/board.cc` | 152 | 板级单例基类 |
| `main/boards/<板名>/*.cc` | — | 具体板子的引脚、显示、音频、工具 |
| `scripts/build.py` | — | 板型/语言/唤醒词 → sdkconfig → 调 idf.py |

## 2. 启动链

```
app_main()                        main.cc:14
 ├─ nvs_flash_init()              WiFi 配置、设备凭证都存在这里
 └─ Application::GetInstance()
     ├─ Initialize()              application.cc:66
     │   ├─ SetDeviceState(starting)
     │   ├─ display->SetupUI()
     │   ├─ audio_service_.Initialize(codec) / Start()
     │   ├─ AudioServiceCallbacks  → 全部转成 EventGroup 事件
     │   ├─ McpServer::AddCommonTools() + AddUserOnlyTools() + LogToolInventory()
     │   ├─ board.SetNetworkEventCallback(...)  → 网络事件进事件组
     │   └─ board.StartNetwork()（异步，不等它）
     └─ Run()                     application.cc:186  永不返回
```

**关键设计：所有跨任务动作都变成事件位**（`MAIN_EVENT_*`，application.h:25-39），
主任务在 `xEventGroupWaitBits` 上等，然后串行处理。这是整个固件避免竞态的核心手法。

`Run()` 里的处理顺序（简化）：错误 → 网络连接/断开 → 激活 → 状态变更 → 播放排空 →
聊天开关 → 开始/停止监听 → **发送音频** → 唤醒词 → VAD → 延时任务 → 时钟。

## 3. 状态机

12 个状态（device_state.h）：`unknown → starting → wifi_configuring → activating → idle ⇄ connecting → listening ⇄ speaking`，
另有 `notifying / upgrading / audio_testing / fatal_error`。

迁移是**白名单**（device_state_machine.cc:35-107），非法迁移只打日志不执行：

```
StateMachine: Invalid state transition: listening -> upgrading
```

关键迁移：

| 从 | 到 | 触发 |
|---|---|---|
| idle | listening | 唤醒词 / 按下 BOOT |
| listening | speaking | 服务器发 `tts start` |
| speaking | listening | 服务器发 `tts stop`（自动模式下继续听） |
| speaking | idle | `tts stop` + 手动模式 |
| 任意 | wifi_configuring | 网络断开 / 长按配网 |

`HandleStateChangedEvent()`（application.cc:1020）是"状态 → 硬件表现"的唯一出口：
显示什么字、LED 什么效果、**开/关语音处理与唤醒词检测**都在这里。

## 4. 音频管线（两条流）

`AudioService` 的注释写得很清楚（audio_service.h:28-38）：

```
① 上行：MIC → [AudioEngine] → 编码队列 → [Opus 编码] → 发送队列 → 服务器
② 下行：服务器 → 解码队列 → [Opus 解码] → 播放队列 → 喇叭
```

| 任务 | 干什么 |
|---|---|
| `audio_input_task` | 从 codec 读 PCM，喂给 AudioEngine，产出待编码帧 |
| `opus_codec_task` | 编码（上行）/ 解码（下行），队列之间搬运 |
| `audio_output_task` | 从播放队列取 PCM 写 codec |

参数：Opus 60ms 帧、上行 16kHz 单声道，下行按服务器 hello 里的 `sample_rate`（常见 24kHz），
不一致时用 `esp_ae_rate_cvt` 重采样。

**AudioEngine 有两套**：`AFE`（esp-sr，带唤醒词/VAD/AEC，S3/P4 用）和 `Lite`（其他芯片）。
所以"唤醒词"是音频引擎的能力，不是应用层的——这解释了很多唤醒词配置为什么在 sdkconfig 里。

## 5. 协议会话（WebSocket 版）

```
设备 → {"type":"hello","version":1,"features":{"mcp":true},
        "audio_params":{"format":"opus","sample_rate":16000,"channels":1,"frame_duration":60}}
服务器 → {"type":"hello","transport":"websocket","session_id":"...",
          "audio_params":{"sample_rate":24000,"frame_duration":60}}
之后：
  二进制帧 = Opus 音频（BinaryProtocol2：version/type/timestamp/payload_size）
  文本帧   = JSON，type ∈ {tts, stt, llm, mcp, system, alert, custom, notify}
```

- `mcp` 消息交给 `McpServer::ParseMessage()`（application.cc:702-705）——这就是工具调用的入口。
- `tts start/sentence_start/stop` 驱动状态机与字幕（application.cc:644-679）。
- 用 WebSocket 还是 MQTT+UDP，由 OTA 下发的配置决定（application.cc:563-570）。

## 6. MCP 工具链路

```
设备启动 → AddTool(...) 注册（板级 InitializeTools）
连接服务器 → hello 声明 features.mcp → 服务器发 tools/list
      → McpServer::GetToolsList：按 8000 字节分页返回（mcp_server.cc:529）
网络 → {"type":"mcp","payload":"{\"method\":\"tools/call\",...}"}
      → ParseMessage → DoToolCall → 你的 lambda → 返回 content:[{type:"text",text:"..."}]
      → 服务器把这段文本喂给大模型，由它组织话术
```

工具回调签名（mcp_server.h:57-59）：

```cpp
ReturnValue = variant<bool,int,string,cJSON*,ImageContent*>;
ToolResult  = expected<ReturnValue, string>;   // 失败返回 std::unexpected("原因")
```

**回调跑在协议任务上**，和音频收放在同一路，所以绝不能阻塞（我们的 DS18B20 采样就放到独立任务里）。

## 7. 板级抽象

```cpp
Board::GetInstance()               // 单例，第一次调用时 create_board()
  └─ 每个板子 .cc 末尾：DECLARE_BOARD(CompactWifiBoard)
       → 定义 create_board() { return new CompactWifiBoard(); }
```

板子要实现：`GetBoardType / GetAudioCodec / GetDisplay / GetLed / GetNetwork / StartNetwork /
SetPowerSaveLevel / GetBoardJson` 等（board.h:68-84）。

我们的加湿器就挂在 `InitializeTools()` 里（`bread-compact-wifi/compact_wifi_board.cc:151`）——
它和 `self.lamp.*` 完全同源，这也是为什么加一行就多三个工具。

## 8. 构建与资源

```
scripts/build.py <board> --name <variant> --language zh-CN --wake-word ...
  ├─ 读 boards/<board>/config.json 的 type 与 builds
  ├─ 生成 CONFIG_BOARD_TYPE_XXX=y / CONFIG_LANGUAGE_ZH_CN=y / CONFIG_SR_WN_...=y
  ├─ 写 build/xiaozhi-build.sdkconfig.defaults（每次重建，手改 sdkconfig 会被覆盖）
  └─ 调 idf.py build

main/CMakeLists.txt:94+  if(CONFIG_BOARD_TYPE_XXX) set(BOARD_DIR "...")   ← 新板要改这里 + Kconfig
                         并 GLOB boards/<BOARD_DIR>/*.cc   ← 所以新增 .cc 不用改 CMake
```

分区（`partitions/v2/16m.csv`）：`ota_0 0x20000 / 0x3F0000`，`ota_1` 同尺寸（支持 A/B 升级），
`assets 0x800000 / 8M`（提示音、字体、表情）。`.ogg` 在构建时被转成 `.S` 编进 assets 分区。

## 9. 最常改的 5 个地方

| 想改什么 | 改哪里 |
|---|---|
| 加一个语音可控功能 | 板级 `InitializeTools()` + `McpServer::AddTool`（参考我们的 `aquarium_tools.cc`） |
| 换唤醒词 / 换语言 | **不要**改代码，用 `build.py --language zh-CN --wake-word nihaoxiaozhi` |
| 加一块新板 | `main/boards/<新目录>/`（config.h + 板子 .cc + config.json）+ Kconfig + CMakeLists if 分支 |
| 改屏幕显示 | `display/` 下的 `OledDisplay / LcdDisplay`，或板级 `GetDisplay()` 返回自己的实现 |
| 改服务器协议 | `protocols/protocol.h` 的虚函数 + 新实现，`InitializeProtocol()` 里选择 |

## 10. 阅读顺序（建议 6 个 30 分钟）

1. **`main.cc` + `application.h`**（约 240 行）：知道有哪些事件、有哪些成员，先建立骨架。
2. **`application.cc:66-301`**：`Initialize()` 与 `Run()` 两个函数读透，就懂"设备怎么活起来"。
3. **`device_state_machine.cc` 全文**（166 行）：状态图就是产品逻辑。
4. **`application.cc:1020` `HandleStateChangedEvent`**：状态如何驱动硬件表现。
5. **`audio/audio_service.h`**（只读注释和成员）+ `audio_service.cc` 里的 `AudioInputTask` / `OpusCodecTask`。
6. **`protocols/websocket_protocol.cc` 全文**（266 行）+ `mcp_server.cc` 的 `ParseMessage/DoToolCall`。

读完这 6 段，你已经能回答 90% 的"这个功能在哪实现"。

## 11. 六个坑（我都踩过）

1. **回调不在主任务**：协议回调、音频回调都在各自任务里，改 UI/状态必须
   `Application::GetInstance().Schedule([]{...})`，否则 LVGL 会崩或状态被踩。
2. **别阻塞协议任务**：`tools/call` 回调里 `vTaskDelay(750)` 会直接卡住音频收发。
3. **工具表有 8000 字节上限**：超了会分页（`nextCursor`），有的服务器不跟页，工具就"消失"了。
   描述写得精炼些。
4. **`sdkconfig` 每次 build 都被 `build.py` 重写**：`menuconfig` 里改的会丢，要用
   `config.json` 的 `sdkconfig_append` 或命令行参数。
5. **状态迁移是白名单**：非法迁移静默失败（只有日志），调试时别怀疑代码没执行，先看日志。
6. **新板要三处改**：Kconfig 选项、CMakeLists 的 if 分支、`build.py` 能发现它（`config.json` 的 type）。

## 12. 我们自己的代码在哪

| 文件 | 内容 |
|---|---|
| `boards/bread-compact-wifi/config.h` | 引脚、阶段开关、投喂参数 |
| `boards/bread-compact-wifi/aquarium_tools.h/.cc` | DS18B20 采样任务、MOS 驱动、舵机、6 个 MCP 工具 |
| `boards/bread-compact-wifi/compact_wifi_board.cc:151` | `InitializeTools()` 挂载点 |

# 小智鱼缸三件套：水温 / 加湿器 / 喂鱼（设备端 MCP 方案）

> 板型 `bread-compact-wifi`（ESP32-S3, 16MB flash, 8MB PSRAM）· 固件 xiaozhi-esp32 v2.5.3 · ESP-IDF v6.1
> 状态：代码已完成并编译通过（2026-11-28），**尚未烧录**（板子当天掉线，需直插 USB 后烧录）

## 一、目标交互

| 你对小智说 | 设备行为 | 播报 |
|---|---|---|
| “当前水温如何” | 读缓存的水温采样值 | 当前水温 26.4 摄氏度，数据是 3 秒前采样的 |
| “打开加湿器” | GPIO2 拉高（继电器吸合） | 加湿器已打开 |
| “喂鱼” | 舵机转 60° 倒一份饲料再回位 | 正在投喂 1 份 |
| “喂两份” | 同上，连续两次 | 正在投喂 2 份 |
| 60 秒内再次“喂鱼” | 拒绝执行 | 距离上次投喂只有 20 秒，最少要间隔 60 秒…… |

## 二、为什么能这么做（机制）

小智固件自带 MCP（Model Context Protocol）服务端，工具由设备注册、由云端大模型调用：

```
「你好小智」→ 唤醒 → ASR → 云端 LLM
   → MCP tools/list（设备返回工具表 + 参数 schema）
   → LLM 选中 self.aquarium.get_water_temp
   → JSON-RPC tools/call → ESP32 回调执行 → 返回文本
   → LLM 组织话术 → TTS 播报
```

- 设备握手声明 `features: {"mcp": true}`（`main/protocols/websocket_protocol.cc`）。
- **后端必须支持 MCP**：官方 xiaozhi.me 与自建 xiaozhi-esp32-server 均支持。
- 工具名用 `self.<模块>.<动作>` 层级风格；描述写中文、把用户可能的说法列进去，命中率明显更高。
- 工具回调运行在协议任务上，**与音频收发共用一路**，所以回调必须立刻返回（见第四节）。

## 三、工具清单

| 工具名 | 参数 | 成功返回 | 失败返回 |
|---|---|---|---|
| `self.aquarium.get_water_temp` | 无 | `当前水温 26.4 摄氏度，数据是 3 秒前采样的` | 探头无读数 / 超一分钟没新数据 |
| `self.humidifier.turn_on` | 无 | `加湿器已打开` | — |
| `self.humidifier.turn_off` | 无 | `加湿器已关闭` | — |
| `self.humidifier.get_state` | 无 | `加湿器现在是开着的` | — |
| `self.feeder.feed` | `portion` int 1–3，默认 1 | `正在投喂 1 份，约 1 秒后结束` | 冷却中 / 上一次未结束 |
| `self.feeder.get_status` | 无 | `空闲，上次投喂在 82 秒前，现在可以投喂` | — |

## 四、三个设计要点（改代码前务必读）

### 1. 采样与播报解耦

DS18B20 一次 12 位转换要 750 ms。若在工具回调里同步读，语音会卡顿甚至丢帧。

实现：独立任务 `ds18b20` 每 5 秒采一次（读一次约 5.8 秒周期），结果加锁存进成员变量；
工具回调只读缓存并附上“几秒前的数据”。回调耗时 < 1 ms。

### 2. 动作类工具幂等 + 限频

投喂是不可撤销的物理动作，模型可能重复调用。`FishFeederServo` 里：

- `busy_` 原子标志：上一次动作没走完，直接拒绝；
- 最小间隔 `FEEDER_MIN_INTERVAL_S = 60`，冷却期内返回明确的拒绝原因（让模型如实转述，而不是假装喂了）；
- 投喂动作放独立任务 + 队列，回调 `xQueueSend(..., 0)` 立即返回。

### 3. 采样失败提示要节流

没插探头时每 5 秒一条 `ESP_LOGW` 会淹没串口日志，因此失败日志一分钟才打一次。

## 五、接线

```
ESP32-S3                        外设
────────────────────────────────────────────────────
GPIO1  ────────────────┬──────  DS18B20 黄线(DQ)
                       │
                    4.7kΩ       ← 必须，DQ 与 3V3 之间
                       │
3V3    ────────────────┴──────  DS18B20 红线(VDD)
GND    ───────────────────────  DS18B20 黑线(GND)

GPIO2  ───────────────────────  继电器模块 IN（或 MOS 管栅极）
5V     ───────────────────────  继电器 VCC
GND    ───────────────────────  继电器 GND（与 ESP32 共地）

GPIO21 ───────────────────────  SG90 橙色(信号)
5V(独立)──────────────────────  SG90 红色(VCC)
GND    ───────────────────────  SG90 棕色(GND，与 ESP32 共地)
```

### 电源（重要）

- **板子必须直插主板后置 USB 口**，不要走 HUB。2026-11-28 实测：挂在 Terminus 2.0 HUB 上时，
  每次跑到 WiFi RF 校准就 `E BOD: Brownout detector was triggered` 循环重启，随后整个串口从系统消失。
- 舵机堵转电流可达 700 mA，继电器吸合瞬间约 70 mA：**单独一路 5V 2A 电源**，与 ESP32 共地，
  不要从板子的 3V3 取电。
- 加湿器若是 **220V 插电款**：只用带光耦隔离的成品继电器模块，强弱电分区、走线不交叉；
  更省心的替代是 5V USB 加湿器（MOS 管直驱）或红外发射（完全电气隔离）。

### 引脚为什么是这三个

| 用途 | 引脚 | 理由 |
|---|---|---|
| DS18B20 | GPIO1 | 空闲，非 strapping |
| 继电器 | GPIO2 | 空闲，带上电默认拉低 |
| 舵机 | GPIO21 | 空闲；避开 GPIO3（strapping）、19/20（USB）、33–37（Octal PSRAM）、26–32（flash） |

## 六、BOM（约 30–40 元）

| 件 | 搜索关键词 | 参考价 | 备注 |
|---|---|---|---|
| 水温探头 | `DS18B20 防水探头 不锈钢 1米` | 5–8 元 | 要三线（红黄黑），不要两线寄生供电款 |
| 上拉电阻 | `4.7K 1/4W 电阻` | 忽略不计 | 一只 |
| 加湿器 | `5V USB 加湿器 模块` | 10–15 元 | 配 `MOS 管驱动模块`（3–5 元）最安全 |
| 继电器（备选） | `5V 继电器模块 光耦隔离 1路` | 4–6 元 | 220V 场景必须用这个 |
| 舵机 | `SG90 9g 舵机` | 6–10 元 | 塑料齿轮够用；长期高频换 MG90S |
| 电源 | `5V 2A 电源适配器 DC 头` | 10 元 | 舵机 + 继电器单独供电 |

## 七、代码位置

| 文件 | 作用 |
|---|---|
| `main/boards/bread-compact-wifi/aquarium_tools.h` | 三个类的声明 |
| `main/boards/bread-compact-wifi/aquarium_tools.cc` | 1-Wire 软实现、采样任务、舵机 PWM、工具注册 |
| `main/boards/bread-compact-wifi/config.h` | 三个引脚 + 投喂角度/间隔宏 |
| `main/boards/bread-compact-wifi/compact_wifi_board.cc` | `InitializeTools()` 里实例化 `AquariumController` |

板型目录下的 `.cc` 会被 `main/CMakeLists.txt` 的 `GLOB` 自动收编，不需要改构建脚本。
投喂角度、停留时间、冷却间隔都在 `config.h` 里，改完重新编译即可。

## 八、编译与烧录

```powershell
# 编译（必须用 build.py，不能 idf.py build）
C:\Users\Administrator\.agents\skills\esp32-xiaozhi\scripts\esp32.cmd `
  -Action build -Board bread-compact-wifi -Variant bread-compact-wifi -Language zh-CN

# 烧录：先试标准流程
C:\Users\Administrator\.agents\skills\esp32-xiaozhi\scripts\esp32.cmd -Action flash -Port COM6
```

若报 `Failed to start stub flasher`（本机 2026-11-28 出现过），退回纯 ROM 模式：

```powershell
$py='C:\Users\Administrator\.espressif\python_env\idf6.1_py3.12_env\Scripts\python.exe'
cd E:\work\code\esp32\xiaozhi-esp32\build
& $py -m esptool --chip esp32s3 -p COM6 -b 115200 --no-stub --before=default-reset --after=hard-reset `
    write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB `
    0x0 bootloader/bootloader.bin 0x8000 partition_table/partition-table.bin `
    0xd000 ota_data_initial.bin 0x800000 generated_assets.bin 0x20000 xiaozhi.bin
```

## 九、验证清单

1. 串口日志出现 6 条新增：
   ```
   I (xxx) MCP: Add tool: self.aquarium.get_water_temp
   I (xxx) MCP: Add tool: self.humidifier.turn_on
   I (xxx) MCP: Add tool: self.humidifier.turn_off
   I (xxx) MCP: Add tool: self.humidifier.get_state
   I (xxx) MCP: Add tool: self.feeder.feed
   I (xxx) MCP: Add tool: self.feeder.get_status
   MCP: 19 tools registered: 12 visible to the model, 7 user-only
   ```
2. 水温：日志出现 `Aquarium: water temperature: 24.31 C`，每 6 秒一条。
3. 工具总表 JSON 必须小于 8000 字节，否则 `tools/list` 会分页；上机时观察是否出现
   `Failed to add tool ... payload size limit`。
4. 语音实测顺序建议：先测 `self.humidifier.get_state`（零风险）→ 水温 → 最后才试喂鱼。
5. 传感器没接时，`get_water_temp` 应返回错误话术而不是崩，这条也要测。

## 十、已知限制

- 投喂冷却计时存在 RAM 里，**重启后清零**；蜂鸣器/断电重启后立刻喂会不受限。
- 只有一个 DS18B20；多点测温需要改为按 ROM 码寻址（`SKIP ROM` 换成 `MATCH ROM`）。
- 水温是 5 秒级采样，不适合做快速温度曲线；要曲线可改成 1 秒并降低分辨率。
- 加湿器只有开关，没有湿度闭环；想自动控湿需要加 DHT22/SHT30 并写定时判断（建议放云端定时，别放固件）。
- 未做持久化状态展示（OLED 不显示水温），因为 LVGL 的 UI 更新需回应用任务。

## 十一、后续可扩展

| 需求 | 做法 |
|---|---|
| 查询湿度、自动开关加湿器 | 加 SHT30（I2C，可与 OLED 共总线），工具 `self.humidifier.get_humidity` |
| 鱼缸灯开关/调光 | 已有 `self.lamp.*` 可复用，把 `LAMP_GPIO` 接到灯带 MOS |
| 定时喂食 | 云端或设备侧 esp_timer，但**设备侧定时必须持久化**，否则重启即失效 |
| 水温过高播报告警 | 采样任务里超阈值调用 `Application::GetInstance().Alert(...)` |
| 水位检测 | 浮球开关接 GPIO 输入，工具 `self.aquarium.get_water_level` |

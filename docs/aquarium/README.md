# smart-fish-tank-control

基于 **xiaozhi-esp32 v2.5.3** 的鱼缸控制器。
硬件：ESP32-S3（16MB flash + 8MB PSRAM，bread-compact-wifi 板型）。
交互：对着小智说话 → 云端大模型选工具 → 设备执行 GPIO/传感器动作。

## 相对上游做了什么

本次提交在 xiaozhi-esp32 之上新增（上游基线 commit `addb1ed`，v2.5.3）：

| 文件 | 说明 |
|---|---|
| `main/boards/bread-compact-wifi/aquarium_tools.h/.cc` | 6 个 MCP 工具：水温、加湿器开关/状态、喂鱼/状态 |
| `main/boards/bread-compact-wifi/config.h` | 引脚定义 + **分阶段开关**（一次只暴露一个功能） |
| `main/boards/bread-compact-wifi/compact_wifi_board.cc` | `InitializeTools()` 里挂 `AquariumController` |
| `docs/aquarium/` | 架构速通、路线图、PCB 规格、自制加湿器清单、电路图 |

其余代码与上游 v2.5.3 一致。

## 目录

```
main/                        固件源码（上游结构）
main/boards/bread-compact-wifi/   ← 本项目的板级代码
  ├── config.h                引脚与阶段开关
  ├── aquarium_tools.h/.cc    鱼缸功能实现
  └── compact_wifi_board.cc   板级初始化
docs/aquarium/               项目文档与图纸
  ├── xiaozhi-architecture.md  固件架构速通（先读这个）
  ├── aquarium-roadmap.md      分阶段计划 + 当前进度
  ├── aquarium-mcp.md          MCP 工具写法
  ├── aquarium-pcb-spec.md     PCB 设计规格
  ├── humidifier-diy-bom.md    自制加湿器电路与清单
  └── images/                  原理图、接线图
```

## 编译与烧录

必须用 `scripts/build.py`（它会生成正确的板型 sdkconfig）；**不要用 `idf.py build`**。

```powershell
# 编译
python scripts\build.py bread-compact-wifi --name bread-compact-wifi --language zh-CN

# 烧录（COM6 换成你的口）
idf.py -p COM6 flash

# 看日志
idf.py -p COM6 monitor
```

环境：ESP-IDF v6.1 + 工具链，`~/.espressif`。

## 阶段开关

`main/boards/bread-compact-wifi/config.h`：

```c
#define AQUARIUM_ENABLE_HUMIDIFIER 1   // 阶段一：已跑通
#define AQUARIUM_ENABLE_TEMP       0   // 阶段二：DS18B20
#define AQUARIUM_ENABLE_FEEDER     0   // 阶段三：舵机
```

关掉的功能不初始化引脚、不注册工具，避免模型调到空壳工具。

## 引脚

| 功能 | GPIO |
|---|---|
| 加湿器（MOS 栅极） | 2 |
| 水温 DS18B20 | 1 |
| 喂鱼舵机 | 21 |
| 水位（预留） | 13 |

## 与上游同步

```powershell
git remote add upstream https://github.com/78/xiaozhi-esp32.git   # 如未添加
git fetch upstream
git diff upstream/main -- main/boards/bread-compact-wifi         # 只看我们的改动
```

本仓库历史是独立根提交（从浅克隆直接推送无法带上上游历史），
同步上游时建议用 `diff` / 手工方式，而不是 `merge`。

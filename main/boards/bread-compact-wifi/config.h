#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// 如果使用 Duplex I2S 模式，请注释下面一行
#define AUDIO_I2S_METHOD_SIMPLEX

#ifdef AUDIO_I2S_METHOD_SIMPLEX

#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_5
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_16

#else

#define AUDIO_I2S_GPIO_WS GPIO_NUM_4
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_5
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_7

#endif


#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define TOUCH_BUTTON_GPIO       GPIO_NUM_47
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_40
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_39

#define DISPLAY_SDA_PIN GPIO_NUM_41
#define DISPLAY_SCL_PIN GPIO_NUM_42
#define DISPLAY_WIDTH   128

#if CONFIG_OLED_SSD1306_128X32
#define DISPLAY_HEIGHT  32
#elif CONFIG_OLED_SSD1306_128X64
#define DISPLAY_HEIGHT  64
#elif CONFIG_OLED_SH1106_128X64
#define DISPLAY_HEIGHT  64
#define SH1106
#else
#error "OLED display type is not selected"
#endif

#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true


// A MCP Test: Control a lamp
#define LAMP_GPIO GPIO_NUM_18

// ---------------------------------------------------------------------------
// 鱼缸 MCP 工具（水温 / 加湿器 / 喂鱼）接线
//   DS18B20 数据脚 -> GPIO1（DQ 与 3V3 之间必须加 4.7kΩ 上拉）
//   加湿器控制脚   -> GPIO2（继电器模块 IN 或 MOS 管栅极，高电平动作）
//   喂鱼舵机信号   -> GPIO21（50Hz PWM，SG90/MG90）
// 避开 0/3/45/46（strapping 脚）、19/20（USB）、26-32（flash）、33-37（Octal PSRAM）
// 以及已被占用的 4/5/6/7/15/16/18/39/40/41/42/43/44/47/48
// ---------------------------------------------------------------------------
#define AQUARIUM_TEMP_GPIO    GPIO_NUM_1
#define HUMIDIFIER_GPIO       GPIO_NUM_2
#define FEEDER_SERVO_GPIO     GPIO_NUM_21

// ---------------------------------------------------------------------------
// 分阶段开关：一个阶段只开一个功能，做完再开下一个。
// 关掉的功能不会注册工具、不会初始化引脚、不会起任务，
// 所以工具表里始终只有“当前真能用”的那几个，模型不会调到空壳工具。
//
//   阶段一 加湿器：HUMIDIFIER=1，其余 0   → 新增 3 个工具
//   阶段二 水温  ：再加 TEMP=1            → 新增 1 个工具
//   阶段三 喂鱼  ：再加 FEEDER=1          → 新增 2 个工具
// ---------------------------------------------------------------------------
#define AQUARIUM_ENABLE_HUMIDIFIER 1
#define AQUARIUM_ENABLE_TEMP       0
#define AQUARIUM_ENABLE_FEEDER     0

// 舵机行程与投喂参数，按你的料盒结构改这几个就行
#define FEEDER_HOME_ANGLE     0      // 待机角度（料盒未开孔位）
#define FEEDER_FEED_ANGLE     60     // 投喂角度（转到这个角度倒出一份）
#define FEEDER_FEED_HOLD_MS   700    // 在投喂角度停留时间
#define FEEDER_MIN_INTERVAL_S 60     // 两次投喂最小间隔，防重复投喂

#endif // _BOARD_CONFIG_H_

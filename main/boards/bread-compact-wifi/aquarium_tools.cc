#include "aquarium_tools.h"

#include <cstdio>
#include <cstring>

#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>

#include "config.h"
#include "mcp_server.h"

#define TAG "Aquarium"

namespace {

// Dallas/Maxim 1-Wire CRC8，多项式 x^8 + x^5 + x^4 + 1
uint8_t DallasCrc8(const uint8_t* data, size_t len) {
    uint8_t crc = 0;
    for (size_t i = 0; i < len; ++i) {
        uint8_t byte = data[i];
        for (int bit = 0; bit < 8; ++bit) {
            uint8_t mix = (crc ^ byte) & 0x01;
            crc >>= 1;
            if (mix) {
                crc ^= 0x8C;
            }
            byte >>= 1;
        }
    }
    return crc;
}

int64_t NowUs() { return esp_timer_get_time(); }

}  // namespace

// ---------------------------------------------------------------------------
// DS18B20
// ---------------------------------------------------------------------------

Ds18b20WaterSensor::Ds18b20WaterSensor(gpio_num_t pin, uint32_t period_ms)
    : pin_(pin), period_ms_(period_ms) {}

Ds18b20WaterSensor::~Ds18b20WaterSensor() {
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
}

bool Ds18b20WaterSensor::Begin() {
    if (pin_ == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "DS18B20 pin is NC, water temperature disabled");
        return false;
    }

    // 开漏输出：既能拉低总线，又能释放给外部 4.7k 上拉拉高
    gpio_config_t config = {
        .pin_bit_mask = (1ULL << pin_),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed for DS18B20: %d", (int)err);
        return false;
    }
    gpio_set_level(pin_, 1);

    BaseType_t ok = xTaskCreate(TaskEntry, "ds18b20", 3072, this, 2, &task_);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create DS18B20 sampling task");
        task_ = nullptr;
        return false;
    }
    return true;
}

void Ds18b20WaterSensor::TaskEntry(void* arg) {
    static_cast<Ds18b20WaterSensor*>(arg)->TaskLoop();
}

void Ds18b20WaterSensor::TaskLoop() {
    int failures = 0;
    while (true) {
        float celsius = 0.0f;
        if (ReadOnce(&celsius)) {
            failures = 0;
            std::lock_guard<std::mutex> lock(mutex_);
            celsius_ = celsius;
            stamp_us_ = NowUs();
            valid_ = true;
            ESP_LOGI(TAG, "water temperature: %.2f C", celsius);
        } else {
            // 一分钟才提示一次，避免没接探头时刷屏
            if (++failures % 12 == 1) {
                ESP_LOGW(TAG, "DS18B20 read failed (check wiring / 4.7k pull-up)");
            }
        }
        // ReadOnce 内部已经等过转换时间，这里再补足采样周期
        vTaskDelay(pdMS_TO_TICKS(period_ms_));
    }
}

bool Ds18b20WaterSensor::Latest(float* celsius, uint32_t* age_s) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid_) {
        return false;
    }
    if (celsius != nullptr) {
        *celsius = celsius_;
    }
    if (age_s != nullptr) {
        int64_t age_us = NowUs() - stamp_us_;
        *age_s = age_us > 0 ? (uint32_t)(age_us / 1000000) : 0;
    }
    return true;
}

bool Ds18b20WaterSensor::Reset() {
    gpio_set_level(pin_, 0);
    esp_rom_delay_us(480);
    gpio_set_level(pin_, 1);
    esp_rom_delay_us(70);
    bool presence = gpio_get_level(pin_) == 0;
    esp_rom_delay_us(430);
    return presence;
}

void Ds18b20WaterSensor::WriteByte(uint8_t value) {
    for (int i = 0; i < 8; ++i) {
        gpio_set_level(pin_, 0);
        if (value & 0x01) {
            esp_rom_delay_us(6);
            gpio_set_level(pin_, 1);
            esp_rom_delay_us(64);
        } else {
            esp_rom_delay_us(60);
            gpio_set_level(pin_, 1);
            esp_rom_delay_us(10);
        }
        value >>= 1;
    }
}

uint8_t Ds18b20WaterSensor::ReadByte() {
    uint8_t value = 0;
    for (int i = 0; i < 8; ++i) {
        gpio_set_level(pin_, 0);
        esp_rom_delay_us(3);
        gpio_set_level(pin_, 1);
        esp_rom_delay_us(10);
        if (gpio_get_level(pin_) != 0) {
            value |= (1 << i);
        }
        esp_rom_delay_us(53);
    }
    return value;
}

bool Ds18b20WaterSensor::ReadOnce(float* celsius) {
    if (!Reset()) {
        return false;
    }
    WriteByte(0xCC);  // SKIP ROM：总线上只有一个器件
    WriteByte(0x44);  // CONVERT T

    // 12 位分辨率转换最长 750ms；这是在采样任务里等，不影响语音
    vTaskDelay(pdMS_TO_TICKS(760));

    if (!Reset()) {
        return false;
    }
    WriteByte(0xCC);
    WriteByte(0xBE);  // READ SCRATCHPAD

    uint8_t scratchpad[9] = {};
    for (int i = 0; i < 9; ++i) {
        scratchpad[i] = ReadByte();
    }
    if (DallasCrc8(scratchpad, 8) != scratchpad[8]) {
        return false;
    }

    int16_t raw = (int16_t)((scratchpad[1] << 8) | scratchpad[0]);
    float value = raw * 0.0625f;
    if (value < -55.0f || value > 125.0f) {
        return false;
    }
    *celsius = value;
    return true;
}

// ---------------------------------------------------------------------------
// 加湿器
// ---------------------------------------------------------------------------

HumidifierRelay::HumidifierRelay(gpio_num_t pin) : pin_(pin) {}

bool HumidifierRelay::Begin() {
    if (pin_ == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "humidifier pin is NC, humidifier disabled");
        return false;
    }
    gpio_config_t config = {
        .pin_bit_mask = (1ULL << pin_),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed for humidifier: %d", (int)err);
        return false;
    }
    // 上电默认关闭，避免重启后加湿器自己一直喷
    gpio_set_level(pin_, 0);
    on_ = false;
    return true;
}

void HumidifierRelay::SetPower(bool on) {
    gpio_set_level(pin_, on ? 1 : 0);
    on_ = on;
    ESP_LOGI(TAG, "humidifier %s", on ? "ON" : "OFF");
}

// ---------------------------------------------------------------------------
// 喂鱼舵机
// ---------------------------------------------------------------------------

namespace {
constexpr ledc_mode_t kLedcMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kLedcTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kLedcChannel = LEDC_CHANNEL_0;
constexpr ledc_timer_bit_t kLedcResolution = LEDC_TIMER_13_BIT;
}  // namespace

FishFeederServo::FishFeederServo(gpio_num_t pin, int home_angle, int feed_angle, int hold_ms,
                                 int min_interval_s)
    : pin_(pin),
      home_angle_(home_angle),
      feed_angle_(feed_angle),
      hold_ms_(hold_ms),
      min_interval_s_(min_interval_s) {}

bool FishFeederServo::Begin() {
    if (pin_ == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "feeder servo pin is NC, feeder disabled");
        return false;
    }

    ledc_timer_config_t timer_config = {
        .speed_mode = kLedcMode,
        .duty_resolution = kLedcResolution,
        .timer_num = kLedcTimer,
        .freq_hz = 50,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %d", (int)err);
        return false;
    }

    ledc_channel_config_t channel_config = {
        .gpio_num = pin_,
        .speed_mode = kLedcMode,
        .channel = kLedcChannel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = kLedcTimer,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&channel_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %d", (int)err);
        return false;
    }
    SetAngle(home_angle_);

    queue_ = xQueueCreate(4, sizeof(int));
    if (queue_ == nullptr) {
        ESP_LOGE(TAG, "failed to create feeder queue");
        return false;
    }
    BaseType_t ok = xTaskCreate(TaskEntry, "fish_feeder", 3072, this, 3, &task_);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create feeder task");
        task_ = nullptr;
        return false;
    }
    return true;
}

void FishFeederServo::TaskEntry(void* arg) {
    static_cast<FishFeederServo*>(arg)->TaskLoop();
}

void FishFeederServo::TaskLoop() {
    int portion = 0;
    while (true) {
        if (xQueueReceive(queue_, &portion, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        for (int i = 0; i < portion; ++i) {
            SetAngle(feed_angle_);
            vTaskDelay(pdMS_TO_TICKS(hold_ms_));
            SetAngle(home_angle_);
            vTaskDelay(pdMS_TO_TICKS(hold_ms_ / 2));
        }
        last_feed_us_.store(NowUs());
        busy_.store(false);
        ESP_LOGI(TAG, "feeding done, portion=%d", portion);
    }
}

void FishFeederServo::SetAngle(int angle) {
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    // 0.5ms~2.5ms 脉宽对应 0~180 度，周期 20ms
    uint32_t pulse_us = 500 + (uint32_t)(angle * 2000 / 180);
    uint32_t duty = pulse_us * ((1u << 13) - 1) / 20000;
    ledc_set_duty(kLedcMode, kLedcChannel, duty);
    ledc_update_duty(kLedcMode, kLedcChannel);
}

bool FishFeederServo::TriggerFeed(int portion, std::string* reason) {
    if (portion < 1) portion = 1;
    if (portion > 3) portion = 3;

    if (busy_.load()) {
        if (reason != nullptr) *reason = "上一次投喂还没结束";
        return false;
    }
    int64_t last = last_feed_us_.load();
    if (last != 0) {
        int touched = (int)((NowUs() - last) / 1000000);
        if (touched < min_interval_s_) {
            if (reason != nullptr) {
                *reason = "距离上次投喂只有 " + std::to_string(touched) + " 秒，最少要间隔 " +
                          std::to_string(min_interval_s_) + " 秒，否则鱼会吃撑、饲料也会坏水";
            }
            return false;
        }
    }
    busy_.store(true);
    if (xQueueSend(queue_, &portion, 0) != pdTRUE) {
        busy_.store(false);
        if (reason != nullptr) *reason = "投喂任务忙，请稍后再试";
        return false;
    }
    return true;
}

int FishFeederServo::LastFeedAgeS() const {
    int64_t last = last_feed_us_.load();
    if (last == 0) {
        return -1;
    }
    return (int)((NowUs() - last) / 1000000);
}

int FishFeederServo::CooldownRemainS() const {
    int age = LastFeedAgeS();
    if (age < 0) {
        return 0;
    }
    int remain = min_interval_s_ - age;
    return remain > 0 ? remain : 0;
}

// ---------------------------------------------------------------------------
// 工具注册
// ---------------------------------------------------------------------------

AquariumController::AquariumController(gpio_num_t temp_pin, gpio_num_t humidifier_pin,
                                       gpio_num_t servo_pin)
    : sensor_(temp_pin),
      humidifier_(humidifier_pin),
      feeder_(servo_pin, FEEDER_HOME_ANGLE, FEEDER_FEED_ANGLE, FEEDER_FEED_HOLD_MS,
              FEEDER_MIN_INTERVAL_S) {
    auto& mcp_server = McpServer::GetInstance();
    int added = 0;

#if AQUARIUM_ENABLE_HUMIDIFIER
    if (humidifier_.Begin()) {
        mcp_server.AddTool(
            "self.humidifier.turn_on",
            "打开加湿器。用户说「打开加湿器」「开一下加湿」「太干了」「加点湿度」时调用。",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                humidifier_.SetPower(true);
                return std::string("加湿器已打开");
            });
        mcp_server.AddTool("self.humidifier.turn_off",
                           "关闭加湿器。用户说「关掉加湿器」「不用加湿了」「太潮了」时调用。",
                           PropertyList(), [this](const PropertyList&) -> ToolResult {
                               humidifier_.SetPower(false);
                               return std::string("加湿器已关闭");
                           });
        mcp_server.AddTool("self.humidifier.get_state", "查询加湿器现在是开着还是关着。",
                           PropertyList(), [this](const PropertyList&) -> ToolResult {
                               return std::string(humidifier_.IsOn() ? "加湿器现在是开着的"
                                                                     : "加湿器现在是关着的");
                           });
        added += 3;
    } else {
        ESP_LOGE(TAG, "humidifier init failed, tools NOT registered");
    }
#endif

#if AQUARIUM_ENABLE_TEMP
    if (sensor_.Begin()) {
        mcp_server.AddTool(
            "self.aquarium.get_water_temp",
            "读取鱼缸当前水温，单位摄氏度。用户问「水温多少」「水凉不凉」「鱼缸几度」「温度合不合适」时调用。"
            "读数来自探头，返回的是最近一次采样值。",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                float celsius = 0.0f;
                uint32_t age_s = 0;
                if (!sensor_.Latest(&celsius, &age_s)) {
                    return std::unexpected(
                        "水温探头还没有有效读数，请检查 DS18B20 的三根线以及 DQ 到 3V3 的 4.7k 上拉电阻");
                }
                if (age_s > 60) {
                    return std::unexpected("水温探头超过一分钟没有新读数了，探头可能脱线或已损坏");
                }
                char buffer[96];
                snprintf(buffer, sizeof(buffer), "当前水温 %.1f 摄氏度，数据是 %u 秒前采样的",
                         celsius, (unsigned)age_s);
                return std::string(buffer);
            });
        added += 1;
    } else {
        ESP_LOGE(TAG, "DS18B20 init failed, tools NOT registered");
    }
#endif

#if AQUARIUM_ENABLE_FEEDER
    if (feeder_.Begin()) {
        mcp_server.AddTool(
            "self.feeder.feed",
            "给鱼投喂鱼食。每次调用只投喂一次，会转动料盒倒出一份饲料。"
            "60 秒内重复调用会被拒绝，避免把鱼喂撑或饲料倒多坏水。用户说「喂鱼」「给鱼喂点食」「投喂」时调用。",
            PropertyList({Property("portion", kPropertyTypeInteger, 1, 1, 3)}),
            [this](const PropertyList& properties) -> ToolResult {
                int portion = properties["portion"].value<int>();
                std::string reason;
                if (!feeder_.TriggerFeed(portion, &reason)) {
                    return std::unexpected(reason);
                }
                return std::string("正在投喂 " + std::to_string(portion) + " 份，约 " +
                                   std::to_string(portion) + " 秒后结束");
            });
        mcp_server.AddTool(
            "self.feeder.get_status",
            "查询喂鱼器状态：是否在投喂、上次投喂多久之前、还要等多久能再喂。", PropertyList(),
            [this](const PropertyList&) -> ToolResult {
                std::string status = feeder_.IsBusy() ? "正在投喂" : "空闲";
                int age = feeder_.LastFeedAgeS();
                if (age < 0) {
                    status += "，开机以来还没喂过";
                } else {
                    status += "，上次投喂在 " + std::to_string(age) + " 秒前";
                    int remain = feeder_.CooldownRemainS();
                    if (remain > 0) {
                        status += "，还要等 " + std::to_string(remain) + " 秒才能再喂";
                    } else {
                        status += "，现在可以投喂";
                    }
                }
                return status;
            });
        added += 2;
    } else {
        ESP_LOGE(TAG, "feeder init failed, tools NOT registered");
    }
#endif

    ESP_LOGI(TAG, "phase config: humidifier=%d temp=%d feeder=%d -> %d tools added",
             AQUARIUM_ENABLE_HUMIDIFIER, AQUARIUM_ENABLE_TEMP, AQUARIUM_ENABLE_FEEDER, added);
}

#ifndef __AQUARIUM_TOOLS_H__
#define __AQUARIUM_TOOLS_H__

// 鱼缸三件套的 MCP 工具实现：
//   1. DS18B20 防水探头读水温（后台采样，工具回调只读缓存，绝不阻塞协议任务）
//   2. 继电器/MOS 驱加湿器（开/关/查状态）
//   3. 舵机转料盒喂鱼（异步执行 + 60 秒限频，防一句话喂两遍）

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

// 单总线 DS18B20，软件模拟 1-Wire（免去额外组件依赖）
class Ds18b20WaterSensor {
public:
    explicit Ds18b20WaterSensor(gpio_num_t pin, uint32_t period_ms = 5000);
    ~Ds18b20WaterSensor();

    bool Begin();
    // 返回最近一次成功采样的水温；age_s 是距离采样时刻的秒数
    bool Latest(float* celsius, uint32_t* age_s) const;

private:
    static void TaskEntry(void* arg);
    void TaskLoop();

    bool Reset();
    void WriteByte(uint8_t value);
    uint8_t ReadByte();
    bool ReadOnce(float* celsius);

    gpio_num_t pin_;
    uint32_t period_ms_;
    TaskHandle_t task_ = nullptr;

    mutable std::mutex mutex_;
    float celsius_ = 0.0f;
    int64_t stamp_us_ = 0;
    bool valid_ = false;
};

// 加湿器：一路 GPIO 推继电器模块或 MOS 管
class HumidifierRelay {
public:
    explicit HumidifierRelay(gpio_num_t pin);
    bool Begin();
    bool IsOn() const { return on_; }
    void SetPower(bool on);

private:
    gpio_num_t pin_;
    bool on_ = false;
};

// 喂鱼舵机：50Hz PWM，投喂动作放到独立任务里跑，回调立即返回
class FishFeederServo {
public:
    FishFeederServo(gpio_num_t pin, int home_angle, int feed_angle, int hold_ms,
                    int min_interval_s);
    bool Begin();

    // 立即返回；busy 或冷却中返回 false 并给出原因
    bool TriggerFeed(int portion, std::string* reason);
    bool IsBusy() const { return busy_; }
    int LastFeedAgeS() const;  // 上次投喂距今秒数，从未投喂返回 -1
    int CooldownRemainS() const;
    int FeedAngle() const { return feed_angle_; }

private:
    static void TaskEntry(void* arg);
    void TaskLoop();
    void SetAngle(int angle);

    gpio_num_t pin_;
    int home_angle_;
    int feed_angle_;
    int hold_ms_;
    int min_interval_s_;

    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<bool> busy_{false};
    std::atomic<int64_t> last_feed_us_{0};
};

// 把上面三个打包成一组工具注册到 McpServer
class AquariumController {
public:
    AquariumController(gpio_num_t temp_pin, gpio_num_t humidifier_pin, gpio_num_t servo_pin);

private:
    Ds18b20WaterSensor sensor_;
    HumidifierRelay humidifier_;
    FishFeederServo feeder_;
};

#endif  // __AQUARIUM_TOOLS_H__

#include "led.h"

#include "driver/ledc.h"

/* LEDC 资源：RCLK 使用 TIMER_1 / CHANNEL_1，这里用 TIMER_0 / CHANNEL_0 */
#define LED_LEDC_MODE       LEDC_LOW_SPEED_MODE
#define LED_LEDC_TIMER      LEDC_TIMER_0
#define LED_LEDC_CHANNEL    LEDC_CHANNEL_0

#define LED_PWM_FREQ_HZ     5000
#define LED_PWM_RESOLUTION  LEDC_TIMER_8_BIT
#define LED_PWM_FULL        ((1u << LED_PWM_RESOLUTION) - 1u)

/* 按 LED_ACTIVE_LEVEL 和亮度百分比算出 LEDC 占空比 */
static uint32_t led_duty_for(bool on)
{
    uint32_t brightness = LED_BRIGHTNESS_PERCENT;
    if (brightness > 100) {
        brightness = 100;
    }

    const uint32_t bright_duty = (brightness * LED_PWM_FULL) / 100u;

    /* 低电平点亮：点亮时占空比 = 全高 - 亮度；熄灭时保持高电平 */
    if (LED_ACTIVE_LEVEL == 0) {
        return on ? (LED_PWM_FULL - bright_duty) : LED_PWM_FULL;
    }
    return on ? bright_duty : 0;
}

void led_init(void)
{
    const ledc_timer_config_t timer_cfg = {
        .speed_mode = LED_LEDC_MODE,
        .duty_resolution = LED_PWM_RESOLUTION,
        .timer_num = LED_LEDC_TIMER,
        .freq_hz = LED_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    const ledc_channel_config_t channel_cfg = {
        .gpio_num = LED_GPIO_PIN,
        .speed_mode = LED_LEDC_MODE,
        .channel = LED_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LED_LEDC_TIMER,
        .duty = led_duty_for(false),
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_cfg));

    led_set(false);     /* 初始化后默认熄灭 */
}

void led_set(bool on)
{
    ESP_ERROR_CHECK(ledc_set_duty(LED_LEDC_MODE, LED_LEDC_CHANNEL, led_duty_for(on)));
    ESP_ERROR_CHECK(ledc_update_duty(LED_LEDC_MODE, LED_LEDC_CHANNEL));
}

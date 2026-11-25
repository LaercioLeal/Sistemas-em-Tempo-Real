#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"

typedef struct {
    gpio_num_t pin;
    uint32_t   periodo_ms;
} led_config_t;

static led_config_t led1 = { GPIO_NUM_2, 1000 };
static led_config_t led2 = { GPIO_NUM_4, 500  };
static led_config_t led3 = { GPIO_NUM_5, 250  };

static void task_pisca_led(void *pvParameters)
{
    led_config_t *cfg = (led_config_t *)pvParameters;

    gpio_reset_pin(cfg->pin);
    gpio_set_direction(cfg->pin, GPIO_MODE_OUTPUT);

    const TickType_t meio = pdMS_TO_TICKS(cfg->periodo_ms / 2);

    for (;;) {
        gpio_set_level(cfg->pin, 1);
        vTaskDelay(meio);
        gpio_set_level(cfg->pin, 0);
        vTaskDelay(meio);
    }
}

void app_main(void)
{
    xTaskCreate(task_pisca_led, "LED_1000", 2048, &led1, 1, NULL);
    xTaskCreate(task_pisca_led, "LED_500",  2048, &led2, 1, NULL);
    xTaskCreate(task_pisca_led, "LED_250",  2048, &led3, 1, NULL);
}
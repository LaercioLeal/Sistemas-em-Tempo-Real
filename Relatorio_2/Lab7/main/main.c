#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#define BUTTON_GPIO        GPIO_NUM_0
#define LED_GPIO           GPIO_NUM_2

#define DEBOUNCE_TIME_MS   200    
#define TASK_STACK_SIZE    2048
#define TASK_PRIORITY      5

static const char *TAG = "APP";

static TaskHandle_t xTask1Handle = NULL;
static TaskHandle_t xTask2Handle = NULL;

//  ISR - executada quando o botão é pressionado (borda de descida)           
static void IRAM_ATTR button_isr_handler(void *arg)
{
    static TickType_t last_tick = 0;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    TickType_t now = xTaskGetTickCountFromISR();
    if ((now - last_tick) < pdMS_TO_TICKS(DEBOUNCE_TIME_MS)) {
        return;
    }
    last_tick = now;

    vTaskNotifyGiveFromISR(xTask1Handle, &xHigherPriorityTaskWoken);
    vTaskNotifyGiveFromISR(xTask2Handle, &xHigherPriorityTaskWoken);

    if (xHigherPriorityTaskWoken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

//  Task 1 - inverte o estado do LED ao receber a notificação                
static void task1(void *pvParameters)
{
    bool led_state = false;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        led_state = !led_state;
        gpio_set_level(LED_GPIO, led_state);
        // ESP_LOGI(TAG, "LED %s", led_state ? "LIGADO" : "DESLIGADO");
    }
}

//  Task 2 - imprime mensagem no terminal ao receber a notificação
static void task2(void *pvParameters)
{
    uint32_t contador = 0;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        contador++;
        ESP_LOGI(TAG, "Botao apertado %lux", (unsigned long)contador);
    }
}

static void gpio_init(void)
{

    gpio_config_t led_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&led_conf);
    gpio_set_level(LED_GPIO, 0);

    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << BUTTON_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&btn_conf);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(BUTTON_GPIO, button_isr_handler, NULL);
}

void app_main(void)
{
    xTaskCreate(task1, "Task1", TASK_STACK_SIZE, NULL, TASK_PRIORITY, &xTask1Handle);
    xTaskCreate(task2, "Task2", TASK_STACK_SIZE, NULL, TASK_PRIORITY, &xTask2Handle);

    gpio_init();

    ESP_LOGI(TAG, "Sistema iniciado. Pressione o botao (GPIO%d).", BUTTON_GPIO);
}

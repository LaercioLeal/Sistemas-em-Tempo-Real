#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"

#define BTN1_PIN  GPIO_NUM_18
#define BTN2_PIN  GPIO_NUM_19

#define PASSO_POLL_MS      10
#define DEBOUNCE_AMOSTRAS   3

typedef struct {
    gpio_num_t    pin_led;
    uint32_t      periodo_ms;
    gpio_num_t    pin_botao;
    TaskHandle_t *alvo;
} led_config_t;

static TaskHandle_t handle_task2 = NULL;
static TaskHandle_t handle_task3 = NULL;

static led_config_t led1 = { GPIO_NUM_2, 1000, BTN1_PIN,   &handle_task2 };
static led_config_t led2 = { GPIO_NUM_4, 500,  BTN2_PIN,   &handle_task3 };
static led_config_t led3 = { GPIO_NUM_5, 250,  GPIO_NUM_NC, NULL         };

static void task_pisca_led(void *pvParameters)
{
    led_config_t *cfg = (led_config_t *)pvParameters;
    const bool tem_botao = (cfg->pin_botao != GPIO_NUM_NC);

    gpio_reset_pin(cfg->pin_led);
    gpio_set_direction(cfg->pin_led, GPIO_MODE_OUTPUT);

    if (tem_botao) {
        gpio_reset_pin(cfg->pin_botao);
        gpio_set_direction(cfg->pin_botao, GPIO_MODE_INPUT);
        gpio_set_pull_mode(cfg->pin_botao, GPIO_PULLUP_ONLY);
    }

    const TickType_t meio  = pdMS_TO_TICKS(cfg->periodo_ms / 2);
    const TickType_t passo = pdMS_TO_TICKS(PASSO_POLL_MS);

    int       nivel_led     = 0;
    TickType_t ultimo       = xTaskGetTickCount();

    int       nivel_estavel = 1;
    int       contador      = 0;
    bool      alvo_pausado  = false;

    for (;;) {
        TickType_t agora = xTaskGetTickCount();
        if ((agora - ultimo) >= meio) {
            nivel_led = !nivel_led;
            gpio_set_level(cfg->pin_led, nivel_led);
            ultimo = agora;
        }

        if (tem_botao) {
            int lido = gpio_get_level(cfg->pin_botao);

            if (lido != nivel_estavel) {
                if (++contador >= DEBOUNCE_AMOSTRAS) {
                    nivel_estavel = lido;
                    contador = 0;

                    if (lido == 0) {                 /* borda de descida = botão acionado */
                        if (alvo_pausado) {
                            vTaskResume(*cfg->alvo);
                        } else {
                            vTaskSuspend(*cfg->alvo);
                        }
                        alvo_pausado = !alvo_pausado;
                    }
                }
            } else {
                contador = 0;
            }
        }

        vTaskDelay(passo);
    }
}

void app_main(void)
{
    xTaskCreate(task_pisca_led, "LED_250",  2048, &led3, 1, &handle_task3);
    xTaskCreate(task_pisca_led, "LED_500",  2048, &led2, 1, &handle_task2);
    xTaskCreate(task_pisca_led, "LED_1000", 2048, &led1, 1, NULL);
}
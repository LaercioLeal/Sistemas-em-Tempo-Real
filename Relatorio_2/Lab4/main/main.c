#include <stdio.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "driver/gpio.h"
#include "esp_log.h"

#include "esp_adc/adc_oneshot.h"

#define PINO_BOTAO          GPIO_NUM_0
#define CANAL_ADC           ADC_CHANNEL_6        /* GPIO34 no ESP32 */
#define UNIDADE_ADC         ADC_UNIT_1

#define TEMPO_POLLING_MS    10
#define TEMPO_DEBOUNCE_MS   30

#define ATENUACAO_ADC       ADC_ATTEN_DB_12

static SemaphoreHandle_t semaforo_botao = NULL;

static adc_oneshot_unit_handle_t adc_handle = NULL;

static void botao_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << PINO_BOTAO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

static void adc_init(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id  = UNIDADE_ADC,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ATENUACAO_ADC,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, CANAL_ADC, &chan_cfg));

}

// Task 1: monitora o botão e sinaliza a Task 2 via semáforo
static void tarefa_botao(void *pvParameters)
{
    (void)pvParameters;

    while (1) {
        if (gpio_get_level(PINO_BOTAO) == 0) {

            vTaskDelay(pdMS_TO_TICKS(TEMPO_DEBOUNCE_MS));

            if (gpio_get_level(PINO_BOTAO) == 0) {
                xSemaphoreGive(semaforo_botao);

                while (gpio_get_level(PINO_BOTAO) == 0) {
                    vTaskDelay(pdMS_TO_TICKS(TEMPO_POLLING_MS));
                }
                vTaskDelay(pdMS_TO_TICKS(TEMPO_DEBOUNCE_MS));
            }
        }

        vTaskDelay(pdMS_TO_TICKS(TEMPO_POLLING_MS));
    }
}

// Espera o semáforo, lê o ADC e exibe o resultado
static void tarefa_adc(void *pvParameters)
{
    (void)pvParameters;

    while (1) {
        if (xSemaphoreTake(semaforo_botao, portMAX_DELAY) == pdTRUE) {
            int bruto = 0;

            esp_err_t err = adc_oneshot_read(adc_handle, CANAL_ADC, &bruto);
            if (err != ESP_OK) {
                continue;
            }

            printf("ADC = %4d\n", bruto);
        }
    }
}

void app_main(void)
{
    botao_init();
    adc_init();

    semaforo_botao = xSemaphoreCreateBinary();
    if (semaforo_botao == NULL) {
        printf("Falha ao criar o semaforo");
        return;
    }

    xTaskCreate(tarefa_botao, "tarefa_botao", 2048, NULL, 5, NULL);
    xTaskCreate(tarefa_adc,   "tarefa_adc",   4096, NULL, 5, NULL);

    printf("Sistema iniciado. Pressione o botao para ler o ADC.");
}
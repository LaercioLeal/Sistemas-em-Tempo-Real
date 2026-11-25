#include <stdio.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"

#define ADC_UNIT_USED        ADC_UNIT_1
#define ADC_CHANNEL_USED     ADC_CHANNEL_6          /* GPIO34 no ESP32 */
#define ADC_BITWIDTH_USED    ADC_BITWIDTH_12

#define ADC_ATTEN_USED       ADC_ATTEN_DB_12

#define SAMPLE_RATE_HZ       100
#define SAMPLE_PERIOD_MS     (1000 / SAMPLE_RATE_HZ)   /* 10 ms */
#define NUM_SAMPLES          100                       /* amostras por média */
#define QUEUE_LENGTH         50

#define ADC_TASK_PRIORITY    5  
#define AVG_TASK_PRIORITY    4
#define TASK_STACK_SIZE      4096

static const char *TAG = "LEITOR_ADC";

static QueueHandle_t        s_adc_queue = NULL;
static adc_oneshot_unit_handle_t s_adc_handle = NULL;

static void adc_init(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_USED,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_USED,
        .bitwidth = ADC_BITWIDTH_USED,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc_handle, ADC_CHANNEL_USED, &chan_cfg));
}

// Amostra o ADC a 100 Hz e envia cada leitura para a fila.
static void adc_task(void *arg)
{
    const TickType_t period = pdMS_TO_TICKS(SAMPLE_PERIOD_MS);
    TickType_t last_wake = xTaskGetTickCount();

    while (1) {
        int raw = 0;

        if (adc_oneshot_read(s_adc_handle, ADC_CHANNEL_USED, &raw) == ESP_OK) {
            if (xQueueSend(s_adc_queue, &raw, 0) != pdTRUE) {
                ESP_LOGW(TAG, "Fila cheia: amostra descartada");
            }
        } else {
            ESP_LOGE(TAG, "Falha na leitura do ADC");
        }

        vTaskDelayUntil(&last_wake, period);
    }
}

// Recebe amostras e imprime a média a cada 100 dados.
static void avg_task(void *arg)
{
    int      buffer[NUM_SAMPLES];
    int      idx = 0;
    int64_t  t_prev = esp_timer_get_time();

    while (1) {
        int sample;

        if (xQueueReceive(s_adc_queue, &sample, portMAX_DELAY) == pdTRUE) {
            buffer[idx++] = sample;

            if (idx >= NUM_SAMPLES) {
                int64_t sum = 0;
                for (int i = 0; i < NUM_SAMPLES; i++) {
                    sum += buffer[i];
                }
                float avg_raw = (float)sum / NUM_SAMPLES;

                int64_t t_now = esp_timer_get_time();
                float elapsed_s = (t_now - t_prev) / 1e6f;
                t_prev = t_now;

                printf("Média de %d amostras: %.1f | intervalo: %.3f s\n", NUM_SAMPLES, avg_raw, elapsed_s);
            

                idx = 0;  
            }
        }
    }
}

void app_main(void)
{
    adc_init();

    s_adc_queue = xQueueCreate(QUEUE_LENGTH, sizeof(int));
    if (s_adc_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar a fila");
        return;
    }

    xTaskCreatePinnedToCore(adc_task, "adc_task", TASK_STACK_SIZE, NULL,
                            ADC_TASK_PRIORITY, NULL, 0);
    xTaskCreatePinnedToCore(avg_task, "avg_task", TASK_STACK_SIZE, NULL,
                            AVG_TASK_PRIORITY, NULL, 1);

    ESP_LOGI(TAG, "Sistema iniciado: ADC a %d Hz, média a cada %d amostras",
             SAMPLE_RATE_HZ, NUM_SAMPLES);
}

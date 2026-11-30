#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "driver/gptimer.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

/* ---------------- Configurações ---------------- */
#define ADC_UNIT_USED       ADC_UNIT_1
#define ADC_CHANNEL_USED    ADC_CHANNEL_6        /* GPIO34 no ESP32 */
#define LED_GPIO            GPIO_NUM_2
#define LIMIAR_ADC          2048                 

#define PERIODO_TASK1_S     3
#define PERIODO_TASK2_S     15

#define QUEUE_LEN           10                   

#define EVT_TASK1           (1 << 0)
#define EVT_TASK2           (1 << 1)

#define TASK1_PRIO          5                    
#define TASK2_PRIO          4
#define TASK_STACK          3072
#define TASK_CORE           ((portNUM_PROCESSORS > 1) ? 1 : 0)

static const char *TAG = "RTOS_ADC";

static EventGroupHandle_t   s_event_group;
static QueueHandle_t        s_adc_queue;
static adc_oneshot_unit_handle_t s_adc_handle;

/* ISR do timer (1 s) */
static bool IRAM_ATTR timer_1s_isr(gptimer_handle_t timer,
                                   const gptimer_alarm_event_data_t *edata,
                                   void *user_ctx)
{
    static uint32_t segundos = 0;
    BaseType_t higher_prio_woken = pdFALSE;
    EventBits_t bits = 0;

    segundos++;

    if ((segundos % PERIODO_TASK1_S) == 0) bits |= EVT_TASK1;
    if ((segundos % PERIODO_TASK2_S) == 0) bits |= EVT_TASK2;

    if (bits) {
        /* Seta os bits de uma só vez (atômico): em 15 s libera as duas tarefas */
        xEventGroupSetBitsFromISR(s_event_group, bits, &higher_prio_woken);
    }
    return (higher_prio_woken == pdTRUE); 
}

/* lê ADC e envia pela fila */
static void task1_adc(void *pv)
{
    while (1) {
        xEventGroupWaitBits(s_event_group, EVT_TASK1,
                            pdTRUE, pdFALSE, portMAX_DELAY);

        int raw = 0;
        if (adc_oneshot_read(s_adc_handle, ADC_CHANNEL_USED, &raw) == ESP_OK) {
            uint16_t valor = (uint16_t)raw;
            if (xQueueSend(s_adc_queue, &valor, 0) != pdTRUE) {
                ESP_LOGW(TAG, "Fila cheia, amostra descartada");
            }
            ESP_LOGI(TAG, "[%2lld s] T1: ADC = %4u -> fila",
                     (long long)(esp_timer_get_time() / 1000000), valor);
        } else {
            ESP_LOGE(TAG, "Falha na leitura do ADC");
        }
    }
}

/* Tarefa 2: média + LED */
static void task2_media(void *pv)
{
    while (1) {
        xEventGroupWaitBits(s_event_group, EVT_TASK2,
                            pdTRUE, pdFALSE, portMAX_DELAY);

        uint32_t soma = 0, n = 0;
        uint16_t valor;

        while (xQueueReceive(s_adc_queue, &valor, 0) == pdTRUE) {
            soma += valor;
            n++;
        }

        if (n == 0) {
            ESP_LOGW(TAG, "T2: fila vazia, nada a processar");
            continue;
        }

        uint32_t media = soma / n;
        bool led_on = (media > LIMIAR_ADC);
        gpio_set_level(LED_GPIO, led_on ? 1 : 0);

        ESP_LOGI(TAG, "[%2lld s] T2: %lu amostras, media = %lu, limiar = %d -> LED %s",
                 (long long)(esp_timer_get_time() / 1000000),
                 (unsigned long)n, (unsigned long)media, LIMIAR_ADC,
                 led_on ? "ON" : "OFF");
    }
}

static void adc_init(void)
{
    adc_oneshot_unit_init_cfg_t unit_cfg = { .unit_id = ADC_UNIT_USED };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_DB_12,       
        .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc_handle, ADC_CHANNEL_USED, &chan_cfg));
}

static void led_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << LED_GPIO,
        .mode         = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(LED_GPIO, 0);
}

static void timer_init(void)
{
    gptimer_handle_t timer = NULL;
    gptimer_config_t cfg = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,           
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&cfg, &timer));

    gptimer_event_callbacks_t cbs = { .on_alarm = timer_1s_isr };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(timer, &cbs, NULL));
    ESP_ERROR_CHECK(gptimer_enable(timer));

    gptimer_alarm_config_t alarm = {
        .alarm_count = 1000000,             /* 1 s */
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(timer, &alarm));
    ESP_ERROR_CHECK(gptimer_start(timer));
}

void app_main(void)
{
    s_event_group = xEventGroupCreate();
    s_adc_queue   = xQueueCreate(QUEUE_LEN, sizeof(uint16_t));
    configASSERT(s_event_group && s_adc_queue);

    adc_init();
    led_init();

    xTaskCreatePinnedToCore(task1_adc,   "Task1_ADC",   TASK_STACK, NULL, TASK1_PRIO, NULL, TASK_CORE);
    xTaskCreatePinnedToCore(task2_media, "Task2_Media", TASK_STACK, NULL, TASK2_PRIO, NULL, TASK_CORE);

    timer_init();

    ESP_LOGI(TAG, "Sistema iniciado.");
}

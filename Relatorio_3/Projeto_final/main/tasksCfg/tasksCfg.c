#include "taskscfg.h"

#include "bffPingPong.h"
#include "calcEnergia.h"
#include "detectEvent.h"
#include "esp_err.h"
#include "esp_log.h"
#include "fft.h"
#include "filtroFIR.h"
#include "i2sMic.h"
#include "notaMusical.h"
#include "projetoCfg.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "tasksCfg";

/* Bits de notificação usados pelos respectivos pares de tarefas.
 * A tarefa FIR distingue bloco de entrada pronto de processamento concluído;
 * a impressão distingue resultados prontos da ocorrência real de evento. */
enum
{
    FIR_INPUT_READY = 1U << 0,        /* Aquisição terminou de preencher input_buffer. */
    FIR_FFT_DONE = 1U << 1,           /* FFT terminou de ler o quadro ping-pong. */
    FIR_ENERGY_DONE = 1U << 2,        /* Energia terminou de ler o quadro ping-pong. */
    I2S_INPUT_CONSUMED = 1U << 0,     /* FIR já pode permitir a próxima leitura I2S. */
    PRINT_NOTE_READY = 1U << 0,       /* Nota do quadro calculada. */
    PRINT_EVENT_READY = 1U << 1,      /* Detecção do quadro concluída, com ou sem evento. */
    PRINT_EVENT_DETECTED = 1U << 2,   /* O detector confirmou um evento neste quadro. */
};

#define PRINT_PERIOD_MS 1024U

/* Prioridades relativas: aquisição e filtragem precedem a análise e a saída. */
enum
{
    PRIORITY_I2S = 6,      /* Mantém a aquisição responsiva quando há dados I2S. */
    PRIORITY_FIR = 5,      /* Filtra o bloco antes das tarefas consumidoras. */
    PRIORITY_PROCESS = 4,  /* FFT e energia executam em paralelo. */
    PRIORITY_RESULT = 3,   /* Detecta evento e identifica a nota. */
    PRIORITY_PRINT = 2,    /* Imprime somente após os dois resultados. */
};

/* Pilhas em bytes (unidade usada por xTaskCreate no ESP-IDF). */
#define STACK_I2S_BYTES 4096     /* Leitura I2S e conversão do bloco. */
#define STACK_FIR_BYTES 4096     /* Filtragem e coordenação do buffer. */
#define STACK_FFT_BYTES 4096     /* Cálculo da FFT e da frequência dominante. */
#define STACK_ENERGY_BYTES 2048 /* Acumulador de energia do bloco. */
#define STACK_RESULT_BYTES 3072 /* Detecção do evento e identificação da nota. */
#define STACK_PRINT_BYTES 3072  /* Formatação e impressão dos resultados. */

static int input_buffer[BLOCK_SIZE];  /* Amostras I2S aguardando filtragem. */
static int *frame_buffer;             /* Quadro filtrado atualmente em análise. */
static float dominant_frequency;      /* Resultado compartilhado da FFT. */
static float frame_energy;            /* Resultado compartilhado do cálculo de energia. */
static NotaInfo current_note;         /* Nota identificada para o quadro atual. */

/* Mantém coerentes os resultados enquanto são atualizados e copiados para impressão. */
static portMUX_TYPE results_mux = portMUX_INITIALIZER_UNLOCKED;

/* Handles permitem que as tarefas enviem notificações umas às outras. */
static TaskHandle_t i2s_task_handle;
static TaskHandle_t fir_task_handle;
static TaskHandle_t fft_task_handle;
static TaskHandle_t energy_task_handle;
static TaskHandle_t event_task_handle;
static TaskHandle_t note_task_handle;
static TaskHandle_t print_task_handle;

/* Bits recebidos parcialmente ficam guardados até que cheguem os demais. */
static uint32_t fir_pending_notifications;
static uint32_t i2s_pending_notifications;
static uint32_t print_pending_notifications;

/* Aguarda todos os bits pedidos e preserva os outros para a próxima espera. */
static void wait_for_notification_bits(uint32_t *pending, uint32_t wanted)
{
    while ((*pending & wanted) != wanted)
    {
        uint32_t received = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &received, portMAX_DELAY) == pdTRUE)
        {
            *pending |= received;
        }
    }

    *pending &= ~wanted;
}

/* Adquire um bloco completo e espera o FIR terminar de copiá-lo antes de
 * reutilizar input_buffer. */
static void task_i2s(void *arg)
{
    (void)arg;

    for (;;)
    {
        const size_t samples_read = mic_read_filter_push(input_buffer);
        if (samples_read != BLOCK_SIZE)
        {
            ESP_LOGW(TAG, "Leitura I2S incompleta: %u/%u amostras",
                     (unsigned)samples_read, (unsigned)BLOCK_SIZE);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        xTaskNotify(fir_task_handle, FIR_INPUT_READY, eSetBits);

        wait_for_notification_bits(&i2s_pending_notifications,
                                  I2S_INPUT_CONSUMED);
    }
}

/* Filtra cada amostra, publica o quadro no ping-pong e acorda os dois ramos
 * de análise. Aguarda FFT e energia terminarem de ler antes de liberar o buffer. */
static void task_fir(void *arg)
{
    (void)arg;

    for (;;)
    {
        wait_for_notification_bits(&fir_pending_notifications, FIR_INPUT_READY);

        for (size_t i = 0; i < BLOCK_SIZE; ++i)
        {
            const int16_t filtered = fir_process_sample((int16_t)input_buffer[i]);
            ESP_ERROR_CHECK(Buffer_push(filtered) ? ESP_OK : ESP_FAIL);
        }

        frame_buffer = Buffer_read();
        ESP_ERROR_CHECK(frame_buffer != NULL ? ESP_OK : ESP_FAIL);

        xTaskNotify(i2s_task_handle, I2S_INPUT_CONSUMED, eSetBits);
        xTaskNotifyGive(fft_task_handle);
        xTaskNotifyGive(energy_task_handle);

        wait_for_notification_bits(&fir_pending_notifications,
                                   FIR_FFT_DONE | FIR_ENERGY_DONE);
        Buffer_release();
    }
}

/* Calcula a frequência dominante do quadro e libera a tarefa de identificação
 * da nota assim que a FFT termina. */
static void task_fft(void *arg)
{
    (void)arg;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        float frequency = 0.0f;
        calcular_fft_e_frequencia(frame_buffer, &frequency);

        portENTER_CRITICAL(&results_mux);
        dominant_frequency = frequency;
        portEXIT_CRITICAL(&results_mux);

        xTaskNotifyGive(note_task_handle);
        xTaskNotify(fir_task_handle, FIR_FFT_DONE, eSetBits);
    }
}

/* Calcula a energia do mesmo quadro em paralelo à FFT e libera o detector. */
static void task_energy(void *arg)
{
    (void)arg;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const float energy = calcula_energia(frame_buffer, BLOCK_SIZE);

        portENTER_CRITICAL(&results_mux);
        frame_energy = energy;
        portEXIT_CRITICAL(&results_mux);

        xTaskNotifyGive(event_task_handle);
        xTaskNotify(fir_task_handle, FIR_ENERGY_DONE, eSetBits);
    }
}

/* Avalia o limiar e o intervalo de bloqueio; sinaliza a impressão se o quadro
 * terminou e inclui um bit adicional quando um evento foi detectado. */
static void task_event(void *arg)
{
    (void)arg;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&results_mux);
        const float energy = frame_energy;
        portEXIT_CRITICAL(&results_mux);

        const bool event_detected = detecta_evento(energy);
        ++block_count;
        const uint32_t notification =
            PRINT_EVENT_READY | (event_detected ? PRINT_EVENT_DETECTED : 0);
        xTaskNotify(print_task_handle, notification, eSetBits);
    }
}

/* Converte a frequência dominante já calculada pela FFT em uma nota musical. */
static void task_note(void *arg)
{
    (void)arg;

    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&results_mux);
        const float frequency = dominant_frequency;
        portEXIT_CRITICAL(&results_mux);

        const NotaInfo note = identificar_nota_musical(frequency);
        portENTER_CRITICAL(&results_mux);
        current_note = note;
        portEXIT_CRITICAL(&results_mux);

        xTaskNotify(print_task_handle, PRINT_NOTE_READY, eSetBits);
    }
}

/* Aguarda o período de 1024 ms, reúne os resultados mais recentes e imprime.
 * O buffer ping-pong é liberado pela tarefa FIR, sem depender desta espera. */
static void task_print(void *arg)
{
    (void)arg;
    const TickType_t period = pdMS_TO_TICKS(PRINT_PERIOD_MS);
    TickType_t last_wake_time = xTaskGetTickCount();

    for (;;)
    {
        vTaskDelayUntil(&last_wake_time, period);
        wait_for_notification_bits(&print_pending_notifications,
                                  PRINT_NOTE_READY | PRINT_EVENT_READY);

        const bool notification_event_detected =
            (print_pending_notifications & PRINT_EVENT_DETECTED) != 0;

        portENTER_CRITICAL(&results_mux);
        const float energy = frame_energy;
        const float frequency = dominant_frequency;
        const NotaInfo note = current_note;
        portEXIT_CRITICAL(&results_mux);

        imprime_evento(notification_event_detected, energy, frequency, note);
        print_pending_notifications &= ~PRINT_EVENT_DETECTED;
    }
}

/* Cria as tarefas consumidoras antes das produtoras para que seus handles
 * estejam disponíveis antes da primeira notificação. Retorna erro se faltar memória. */
esp_err_t tasks_cfg_start(void)
{
    struct task_config
    {
        TaskFunction_t function; /* Função executada pela tarefa. */
        const char *name;        /* Nome visível em ferramentas de diagnóstico. */
        uint32_t stack_size;     /* Tamanho de pilha em bytes. */
        UBaseType_t priority;    /* Prioridade de escalonamento FreeRTOS. */
        TaskHandle_t *handle;    /* Destino do handle criado pelo FreeRTOS. */
    };

    /* A ordem garante que cada tarefa notificadora tenha seu destino criado. */
    const struct task_config tasks[] = {
        {task_print, "result_print", STACK_PRINT_BYTES, PRIORITY_PRINT, &print_task_handle},
        {task_event, "event_detect", STACK_RESULT_BYTES, PRIORITY_RESULT, &event_task_handle},
        {task_note, "note_identify", STACK_RESULT_BYTES, PRIORITY_RESULT, &note_task_handle},
        {task_energy, "energy_calc", STACK_ENERGY_BYTES, PRIORITY_PROCESS, &energy_task_handle},
        {task_fft, "fft", STACK_FFT_BYTES, PRIORITY_PROCESS, &fft_task_handle},
        {task_fir, "fir", STACK_FIR_BYTES, PRIORITY_FIR, &fir_task_handle},
        {task_i2s, "i2s_mic", STACK_I2S_BYTES, PRIORITY_I2S, &i2s_task_handle},
    };

    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); ++i)
    {
        if (xTaskCreate(tasks[i].function, tasks[i].name, tasks[i].stack_size,
                        NULL, tasks[i].priority, tasks[i].handle) != pdPASS)
        {
            ESP_LOGE(TAG, "Falha ao criar a tarefa %s", tasks[i].name);
            return ESP_ERR_NO_MEM;
        }
    }

    return ESP_OK;
}

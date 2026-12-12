#include "bffPingPong.h"
#include "esp_err.h"
#include "filtroFIR.h"
#include "i2sMic.h"
#include "taskscfg.h"

void app_main(void)
{
    Buffer_init();
    fir_init();
    i2s_mic_init();
    ESP_ERROR_CHECK(tasks_cfg_start());
}

#include "flash_task.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done;
} fcall_t;

static void fcall_task(void *p)
{
    fcall_t *c = p;
    c->fn(c->arg);
    xSemaphoreGive(c->done);
    vTaskDelete(NULL);
}

void flash_run(void (*fn)(void *), void *arg)
{
    fcall_t c = {fn, arg, xSemaphoreCreateBinary()};
    xTaskCreate(fcall_task, "flash", 4096, &c, 5, NULL);  // internal stack
    xSemaphoreTake(c.done, portMAX_DELAY);
    vSemaphoreDelete(c.done);
}

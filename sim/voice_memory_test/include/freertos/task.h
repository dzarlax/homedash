#pragma once
#include "freertos/FreeRTOS.h"
void vTaskDelay(unsigned);
void vTaskDelete(void *);
int xTaskCreatePinnedToCore(void (*)(void *),const char *,unsigned,void *,unsigned,TaskHandle_t *,int);

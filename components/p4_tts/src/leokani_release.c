/* Leokani keeps its internal RAM and its worker task for good, in static variables of lk_eng_p4_linear.c. This file is
 * compiled in place of that one: it includes it unchanged, and adds the way back. */
#include "lk_eng_p4_linear.c"

#include "leokani_release.h"

void leokani_release(void)
{
    lk_p4_set_model(NULL);          /* frees what belongs to the model */
    if (go) {
        TaskHandle_t task = xTaskGetHandle("lk_worker");
        if (task) {
            while (eTaskGetState(task) != eBlocked) {       /* it may still be on its way back to waiting */
                vTaskDelay(1);
            }
            vTaskDelete(task);
        }
        vSemaphoreDelete(go);
    }
    if (done) {
        vSemaphoreDelete(done);
    }
    go = done = NULL;
    for (int c = 0; c < 2; c++) {
        for (int k = 0; k < 2; k++) {
            heap_caps_free(wrow[c][k]);
            wrow[c][k] = NULL;
        }
    }
    heap_caps_free(xt);
    xt = NULL;
    xt_cap = 0;
}

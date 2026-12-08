/**
 * GrihaSetu Voice-Integration — speech-recognition model registry
 */

#include "sr_models.h"

extern "C" srmodel_list_t* sr_models_get(void) {
    static srmodel_list_t* models = esp_srmodel_init("model");
    return models;
}

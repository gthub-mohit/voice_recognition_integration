/**
 * GrihaSetu Voice-Integration — speech-recognition model registry
 */

#ifndef VOICE_SR_MODELS_H
#define VOICE_SR_MODELS_H

#include "model_path.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Single lazy init of the esp-sr model list from the `model` partition. */
srmodel_list_t* sr_models_get(void);

#ifdef __cplusplus
}
#endif

#endif // VOICE_SR_MODELS_H

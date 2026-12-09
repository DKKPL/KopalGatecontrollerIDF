#include "config/factory_defaults.h"

#include "config/advanced_settings.h"
#include "esp_log.h"

static const char* TAG = "factory_defaults";

const char* toString(ParameterSet set)
{
    switch (set) {
    case ParameterSet::Terminus: return "Terminus";
    case ParameterSet::Pretorian: return "Pretorian";
    case ParameterSet::Aluette: return "Aluette";
    case ParameterSet::TaurusT2EVA: return "TaurusT2EVA";
    }
    return "Unknown";
}

// The value in the column of this gate model; model is the ParameterSet number (0-3).
template <typename T>
static T pick(int model, T terminus, T pretorian, T aluette, T taurusT2Eva)
{
    const T columns[] = {terminus, pretorian, aluette, taurusT2Eva};
    return columns[model];
}

// One line per setting, one column per gate model (was ApplyDefaults and the four ResetTo...Defaults methods).
void applyFactoryDefaults(ParameterSet set, AdvancedValues& v)
{
    // The ParameterSet numbers are fixed (they are saved in NVS); an unknown model changes nothing.
    const int model = static_cast<int>(set);
    if (model < 0 || model > 3) {
        return;
    }
    ESP_LOGI(TAG, "ResetTo%sDefaults called", toString(set));

                                        // Terminus Pretorian Aluette TaurusT2EVA
    v.spdTch                 = pick(model, 0.3,     0.3,      0.7,    0.3);
    v.spdExtForce            = pick(model, 1.0,     1.0,      0.0,    1.0);
    v.spdUnlck               = pick(model, 0.12,    0.12,     0.88,   0.12);
    // Aluette with a 6 PPR encoder: pulsesPerMeter = 1773.4, encPpr = 6.0 (the 3 PPR values are below)
    v.pulsesPerMeter         = pick(model, 457.8,   717.8,    886.7,  717.8);
    v.encPpr                 = pick(model, 3.0f,    3.0f,     3.0f,   3.0f);
    v.accC                   = pick(model, 3.1,     4.7,      4.7,    4.7);
    v.decC                   = pick(model, 4.7,     4.7,      4.7,    4.7);
    v.accO                   = pick(model, 3.1,     3.1,      4.7,    4.7);
    v.decO                   = pick(model, 3.1,     3.1,      4.7,    4.7);
    v.appC                   = pick(model, 1.15,    1.15,     1.15,   1.15);
    v.appO                   = pick(model, 0.85,    0.85,     0.85,   0.85);
    v.spdHiC                 = pick(model, 0.70,    0.70,     0.3,    0.70);
    v.spdHiO                 = pick(model, 1.0,     0.70,     0.0,    0.7);
    v.spdLoC                 = pick(model, 0.10,    0.10,     0.9,    0.10);
    v.spdLoO                 = pick(model, 0.10,    0.10,     0.9,    0.10);
    v.tqOps                  = pick(model, 1.0,     1.0,      1.0,    1.0);
    v.tqSfty                 = pick(model, 0.6,     0.8,      0.8,    1.0);
    v.useQuadratureEncoder   = pick(model, false,   false,    true,   false);
    v.invertEncoderCount     = pick(model, false,   false,    false,  false);
    v.invertMotorDirection   = pick(model, false,   false,    true,   false);
    v.useDualDirectionInputs = pick(model, false,   false,    true,   false);
    v.solenoidMagnet         = pick(model, true,    true,     false,  true);
}

#pragma once
#include "GRuntimeApi.h"

namespace GRuntime {
// View-wide vegetation controls. Neutral lighting and still air by default.
struct VegetationEffectsSettings {
    float LODTransitionWidth=4; // Total band in metres. Zero selects hard LOD boundaries.
    bool SmoothBillboards=true;
    float WindStrength=0; // Horizontal deflection per metre of height, [0,1].
    float WindSpeed=1; // Cycles per second, non-negative.
    Vector2 WindDirection{1,0}; // World XZ, normalized when used.
    float LeafTransmission=0; // [0,1] backlight on alpha-clipped foliage.
    Color SeasonTint{1,1,1,1}; // Linear RGB multiplier, alpha ignored.
    float DistanceAAStart=40, DistanceAAEnd=80; // Metres, end must exceed start.
    // [0,1] distant foliage alpha filtering in supersampled color and shadow masks.
    // This never changes the project sample grid. Native color keeps the authored cutoff.
    float DistanceAAStrength=0;
    bool UseFixedTime=false;
    double FixedTimeSeconds=0;
};

// Optional extension queried via dynamic_cast on IRuntimeViewport. Settings apply
// to this viewport only and are not serialized in a scene or material.
class GRUNTIME_PUBLIC_TYPE IVegetationEffectsView {
public:
    // Invalid values return false and leave all the previous settings in place.
    virtual bool SetVegetationEffects(const VegetationEffectsSettings& settings)=0;
    virtual VegetationEffectsSettings GetVegetationEffects() const=0;
protected:
    virtual ~IVegetationEffectsView()=default;
};
}

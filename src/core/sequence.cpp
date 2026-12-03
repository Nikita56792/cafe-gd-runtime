#include "sequence.h"

void Sequence::update(float dt) {
    if (!active) return;
    
    if (currentStep < steps.size()) {
        bool stepFinished = steps[currentStep](dt);
        if (stepFinished) {
            currentStep++;
            // Try to execute the next step immediately if dt could push through multiple instant calls
            // For now, simpler implementation: next step runs next frame or instantly if recursive loops are avoided.
            while (currentStep < steps.size()) {
                // If the next step is an instant fn, it might complete in 0 dt.
                // We pass 0 dt to evaluate.
                if (steps[currentStep](0.0f)) {
                    currentStep++;
                } else {
                    break;
                }
            }
        }
    }
    
    if (currentStep >= steps.size()) {
        active = false;
        finished.emit();
    }
}

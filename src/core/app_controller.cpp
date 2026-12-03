#include "app_controller.h"
#include <whb/log.h>

void AppController::quit() {
    WHBLogPrint("AppController::quit()");
    if (onQuit) onQuit();
}

void AppController::reloadScene(const std::string& name) {
    WHBLogPrintf("AppController::reloadScene(%s)", name.c_str());
    if (onSceneChange) onSceneChange(name);
}

void AppController::setPaused(bool paused) {
    paused_ = paused;
    WHBLogPrintf("AppController::setPaused(%d)", (int)paused);
    if (onPauseChange) onPauseChange(paused);
}

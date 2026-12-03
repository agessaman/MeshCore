#pragma once

#include <helpers/ui/ObserverUITask.h>

// Observer UI for text displays: the upstream server screens plus the observer
// setup-portal screen, network address and runtime display settings.
class UITask : public ObserverUITask {
public:
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) { }
};

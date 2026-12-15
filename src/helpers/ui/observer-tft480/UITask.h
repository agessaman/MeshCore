#pragma once
#include <helpers/ui/ObserverUITask.h>

class UITask : public ObserverUITask {
public:
  UITask(mesh::MainBoard* board, DisplayDriver* display) : ObserverUITask(board, display) {}
};

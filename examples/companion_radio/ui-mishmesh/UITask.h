#pragma once

// lets main.cpp and the variants pull in MishmeshUITask.h, and swap the generic
// "Loading..." boot text for our splash
#define MISHMESH_UI 1

// target.h includes this file, and the full class needs MyMesh.h, which includes
// target.h. So only the name is declared here.
class UITask;

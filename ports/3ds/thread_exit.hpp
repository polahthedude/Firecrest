#pragma once

// Destroys the calling thread's thread_local objects (thread_exit.cpp says why it has to be called).
void runThreadDestructors();

#pragma once

#include <QStringList>

// Whether these arguments (without the program's name) want the command line
// rather than the window, and so must run without a display.
bool isCommandLine(const QStringList &arguments);

// Runs them. Results go to stdout, everything else to stderr; returns 0 when it
// worked, 1 when it didn't, and 2 for a command it doesn't understand.
int runCommandLine(int argc, char *argv[]);

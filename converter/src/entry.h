// Entry points of the converter logic, shared by the command-line tools and the standalone converter window.
// main.cpp / occ.cpp include their normal main() wrappers unless the matching W3D_*_NO_MAIN macro is defined.
#pragma once

int w3dCliMain(int argc, char** argv);   // w3dconv command line
int w3dOccMain(int argc, char** argv);   // w3docc (horizon / visibility) command line

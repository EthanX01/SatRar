#include "satrar/app/CommandShell.hpp"
#include "satrar/rar/Optimizer.hpp"

#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "rar_optimize") {
        try {
            return satrar::rar::runOptimizeCommand(argc, argv);
        } catch (const std::exception& ex) {
            std::cerr << "error: " << ex.what() << '\n';
            return 1;
        }
    }
#ifdef _WIN32
    const bool interactive = _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
    const bool interactive = isatty(fileno(stdin)) && isatty(fileno(stdout));
#endif
    satrar::app::CommandShell shell;
    shell.run(interactive);
    return 0;
}

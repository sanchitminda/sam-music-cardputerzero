#include "daemon/server.hpp"
#include "protocol.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

// Detach into the background: double-fork, new session, stdio -> /dev/null.
static void daemonize() {
    if (fork() > 0) _exit(0);
    setsid();
    if (fork() > 0) _exit(0);

    int fd = open("/dev/null", O_RDWR);
    if (fd != -1) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) close(fd);
    }
}

int main(int argc, char** argv) {
    bool background = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--daemon") == 0) background = true;
        else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: cardputer-musicd [--daemon]\n"
                        "  Serves audio playback on %s\n"
                        "  Music directory: %s (override with $CP_MUSIC_DIR)\n",
                        proto::socket_path().c_str(), proto::music_dir().c_str());
            return 0;
        }
    }

    Server server(proto::music_dir());

    // Detach BEFORE starting the audio engine: miniaudio spawns its own device
    // thread, and only the calling thread survives a fork(). Daemonizing first
    // keeps that thread in the long-lived process.
    if (background) daemonize();

    if (!server.start(proto::socket_path())) return 1;
    server.run();
    return 0;
}

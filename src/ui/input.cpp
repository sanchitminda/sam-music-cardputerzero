#include "ui/input.hpp"

#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

static int open_nonblock(const char* path) {
    int fd = ::open(path, O_RDONLY | O_NONBLOCK);
    return fd;
}

bool Keyboard::open() {
    // 1) Explicit override.
    if (const char* env = std::getenv("CP_KBD")) {
        if (env[0] && (fd_ = open_nonblock(env)) >= 0) return true;
    }
    // 2) The stable by-path node the launcher uses.
    fd_ = open_nonblock("/dev/input/by-path/platform-3f804000.i2c-event");
    if (fd_ >= 0) return true;

    // 3) Scan /dev/input/event* for a device named like the TCA8418 keyboard.
    DIR* d = ::opendir("/dev/input");
    if (!d) return false;
    struct dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        if (std::strncmp(e->d_name, "event", 5) != 0) continue;
        std::string path = std::string("/dev/input/") + e->d_name;
        int fd = open_nonblock(path.c_str());
        if (fd < 0) continue;
        char name[256] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
            if (std::strstr(name, "tca8418") || std::strstr(name, "TCA8418") ||
                std::strstr(name, "keypad") || std::strstr(name, "Keyboard")) {
                ::closedir(d);
                fd_ = fd;
                return true;
            }
        }
        ::close(fd);
    }
    ::closedir(d);
    return false;
}

void Keyboard::close() {
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

int Keyboard::next_key() {
    if (fd_ < 0) return -1;
    struct input_event ev;
    while (true) {
        ssize_t n = ::read(fd_, &ev, sizeof(ev));
        if (n != (ssize_t)sizeof(ev)) return -1;   // EAGAIN or short read: drained
        if (ev.type != EV_KEY) continue;
        if (ev.code == KEY_LEFTSHIFT || ev.code == KEY_RIGHTSHIFT) {
            shift_ = ev.value != 0;
            continue;
        }
        if (ev.value == 1)
            return ev.code;                        // 1 = key press (ignore autorepeat)
    }
}

#pragma once

// Reads the CardputerZero keyboard (TCA8418) as raw Linux evdev key codes.
// The launcher shares the device with us (no exclusive grab), so we open it
// read-only and translate key presses ourselves.
class Keyboard {
public:
    bool open();   // finds the tca8418 device (or $CP_KBD); true on success
    void close();
    int fd() const { return fd_; }

    // Returns the next pressed/repeated KEY_* code, or -1 when no more are queued.
    // Non-blocking; call repeatedly until it returns -1.
    int next_key();
    // True while a Shift key is held (tracked from press/release events).
    bool shift() const { return shift_; }

private:
    int fd_ = -1;
    bool shift_ = false;
};

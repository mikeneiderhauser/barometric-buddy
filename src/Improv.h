#pragma once
// Improv Wi-Fi over the USB serial port: the browser flasher (ESP Web Tools) or tools/improv.py sends the
// Wi-Fi name and password right after an install, so nobody has to join the setup AP. Main loop only.
// New credentials are tried first and saved only once the unit has joined that network; if it can't
// within 25 s, it goes back to the saved network (or the setup AP).
namespace Improv {
void loop();
}

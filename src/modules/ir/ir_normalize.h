#ifndef __IR_NORMALIZE_H__
#define __IR_NORMALIZE_H__

#include <Arduino.h>

 // IR learn-and-normalize.
//
// `IrRead` saves whatever the demodulator handed over: a burst of marks and
// spaces with jitter, sometimes with the repeat frame glued on the end. This
// models the capture against one base unit (te), snaps every duration to it,
 // names the protocol when the decoder recognised one, and writes a.ir that is
// both smaller and more portable than the raw dump. Durations that the model
// cannot explain are kept literal instead of being bent into shape.
class IRrecv;

namespace IrNorm {

// Capture one waveform (up to `timeoutSec`), normalise it and optionally save it
// under /BruceIR. Returns a human report, or an empty string with `err` set.
// Saving re-transmits the normalized waveform and re-receives it; a timing
// mismatch is refused instead of writing a broken code.
String capture(int timeoutSec, bool save, String &err);

// Re-transmit and compare a raw timing list against what the receiver hears.
// Reuses the caller's receiver because IRremoteESP8266 keeps its capture
// buffer in a shared global; the receiver is left disabled on return.
bool verify(IRrecv &ir, const uint16_t *durations, uint16_t len, String &err);

// Standalone loopback check: capture, re-transmit and compare, no file saved.
String loopback(int timeoutSec, String &err);

// The panel wrapper: asks for the listen window, captures and shows the report.
void menu();

} // namespace IrNorm

#endif

#include "ir_normalize.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/scrollableTextArea.h"
#include "core/sd_functions.h"
#include "ir_utils.h"
#include "core/sound_theme.h"
#include <IRrecv.h>
#include <IRsend.h>
#include <IRutils.h>
#include <esp_heap_caps.h>
#include <globals.h>

namespace IrNorm {

namespace {

constexpr int kTeMin = 40;
constexpr int kTeMax = 5000;

struct IrMemLog {
    const char *name;
    size_t inBefore;
    size_t psBefore;
    explicit IrMemLog(const char *n) : name(n), inBefore(ESP.getFreeHeap()), psBefore(ESP.getFreePsram()) {
        Serial.printf("mem %s before internal=%u psram=%u\n", n, (unsigned)inBefore, (unsigned)psBefore);
    }
    ~IrMemLog() {
        Serial.printf(
            "mem %s after internal=%u psram=%u\n", name, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram()
        );
    }
};

String protocolName(const decode_results &r) {
    if (r.decode_type == decode_type_t::UNKNOWN) return "RAW";
    String s = typeToString(r.decode_type, r.repeat);
    if (s.length() == 0) return "RAW";
    s.replace(" ", "_");
    return s;
}

// Every IR encoding is built on one base unit: NEC's 560 us, RC5's 889 us, the
// AC protocols' 430 us. The shortest mark that repeats is that unit - the
// nominal ``te''. A histogram (50 us buckets) is used instead of a gcd because
// a single noisy sample would otherwise drag the whole model.
uint16_t estimateTe(const uint16_t *d, uint16_t n) {
    uint16_t hist[64] = {0}; // 50 us buckets, up to 3200 us
    for (uint16_t i = 0; i < n; i += 2) { // marks are even indices
        const uint16_t v = d[i];
        if (v < kTeMin || v > 3200) continue;
        hist[v / 50]++;
    }
    // Pick the most common mark length, not merely the first bucket with two
    // hits: a short leading spike (or contact noise) repeats a couple of times
    // in the 100-200 us range and would otherwise be mistaken for te, pulling
    // the whole snapped model off by a factor of three.
    int best = -1;
    for (int b = 1; b < 64; b++) {
        if (hist[b] >= 2 && (best < 0 || hist[b] > hist[best])) best = b;
    }
    if (best >= 0) return (uint16_t)(best * 50 + 25);

    // Nothing repeated: the shortest valid mark is the best available unit.
    uint16_t shortest = 0;
    for (uint16_t i = 0; i < n; i += 2) {
        if (d[i] >= kTeMin && (shortest == 0 || d[i] < shortest)) shortest = d[i];
    }
    return shortest;
}

// Snap one duration to the nearest whole multiple of te. The residual decides
// whether the model really explains it: anything off by more than a quarter is
// kept literal, because silently rewriting an unexplained pulse is how a
// "normalised" capture stops working on the device it was learned from.
uint16_t snapTo(uint16_t v, uint16_t te, bool &explained) {
    if (te == 0) {
        explained = false;
        return v;
    }
    int k = (v + te / 2) / te;
    if (k < 1) k = 1;
    if (k > 255) k = 255;
    const uint32_t snapped = (uint32_t)k * te;
    const int diff = (int)v - (int)snapped;
    const int absDiff = diff < 0 ? -diff : diff;
    explained = (uint32_t)absDiff * 4 <= (uint32_t)v; // within 25%
    return (uint16_t)(snapped > 0xFFFF ? 0xFFFF : snapped);
}

} // namespace

bool verify(IRrecv &ir, const uint16_t *durations, uint16_t len, String &err) {
    IrMemLog _mem("ir_loopback");
    if (!durations || len < 2) {
        err = "nothing to verify";
        return false;
    }
    const uint16_t sendLen = len > 1024 ? 1024 : len;
    // The receiver may still be listening (standalone loopback). Detach it
    // BEFORE setup_ir_pin(): gpio_reset_pin() on a pin owned by an active
    // receiver detaches/asserts the interrupt the capture depends on.
    ir.disableIRIn();
    setup_ir_pin(bruceConfigPins.irRx, INPUT);
    ir.enableIRIn();
    IRsend irsend(bruceConfigPins.irTx);
    irsend.begin();
    irsend.sendRaw(durations, sendLen, 38000);
    digitalWrite(bruceConfigPins.irTx, LED_OFF);

    const uint32_t end = millis() + 1500UL;
    decode_results echo;
    bool got = false;
    while ((int32_t)(millis() - end) < 0) {
        if (ir.decode(&echo)) {
            got = true;
            break;
        }
        delay(5);
        yield();
    }
    ir.disableIRIn();
    if (!got) {
        err = "loopback: no echo received";
        return false;
    }
    const uint16_t rlen = getCorrectedRawLength(&echo);
    uint16_t *raw = resultToRawArray(&echo);
    if (!raw || rlen == 0) {
        if (raw) delete[] raw;
        err = "loopback: empty echo";
        return false;
    }
    // Compare timings: length within a few transitions and each pulse within
    // 35% or 100 us of the sent timing. Reject a mismatch instead of saving it.
    int cmp = rlen < sendLen ? rlen : sendLen;
    int bad = 0;
    for (int i = 0; i < cmp; i++) {
        int a = durations[i];
        int b = raw[i];
        int diff = a > b ? a - b : b - a;
        int tol = (a * 35) / 100;
        if (tol < 100) tol = 100;
        if (diff > tol) bad++;
    }
    int lenDiff = rlen > sendLen ? rlen - sendLen : sendLen - rlen;
    delete[] raw;
    if (cmp < (int)sendLen * 3 / 4 || lenDiff > (int)sendLen / 3 + 4 || bad > (cmp * 20) / 100) {
        err = "loopback mismatch: sent " + String(sendLen) + " got " + String(rlen) + " bad=" + String(bad);
        return false;
    }
    return true;
}

String loopback(int timeoutSec, String &err) {
    if (timeoutSec < 1) timeoutSec = 1;
    if (timeoutSec > 60) timeoutSec = 60;
    setup_ir_pin(bruceConfigPins.irRx, INPUT);
    IRrecv ir(bruceConfigPins.irRx, SAFE_STACK_BUFFER_SIZE / 2, 50);
    ir.enableIRIn();
    const uint32_t end = millis() + (uint32_t)timeoutSec * 1000UL;
    decode_results results;
    bool got = false;
    while ((int32_t)(millis() - end) < 0) {
        if (ir.decode(&results)) {
            got = true;
            break;
        }
        delay(10);
        yield();
    }
    if (!got) {
        ir.disableIRIn();
        err = "no IR signal in " + String(timeoutSec) + "s";
        return "";
    }
    const uint16_t len = getCorrectedRawLength(&results);
    uint16_t *raw = resultToRawArray(&results);
    ir.disableIRIn();
    if (!raw || len == 0) {
        if (raw) delete[] raw;
        err = "empty capture";
        return "";
    }
    String why;
    bool ok = verify(ir, raw, len, why);
    uint16_t te = estimateTe(raw, len);
    String report = "irloop: " + String(ok ? "PASS" : "FAIL") + " " + protocolName(results) + ", te " +
                    String(te) + " us, " + String(len) + " marks/spaces, echo=" + String(ok ? "match" : why);
    delete[] raw;
    if (!ok) {
        err = why;
        return report;
    }
    return report;
}

String capture(int timeoutSec, bool save, String &err) {
    IrMemLog _mem("irnorm");
    if (timeoutSec < 1) timeoutSec = 1;
    if (timeoutSec > 60) timeoutSec = 60;

    setup_ir_pin(bruceConfigPins.irRx, INPUT);
    IRrecv ir(bruceConfigPins.irRx, SAFE_STACK_BUFFER_SIZE / 2, 50);
    ir.enableIRIn();

    const uint32_t end = millis() + (uint32_t)timeoutSec * 1000UL;
    decode_results results;
    bool got = false;
    while ((int32_t)(millis() - end) < 0) {
        if (ir.decode(&results)) {
            got = true;
            break;
        }
        delay(10);
        yield();
    }
    if (!got) {
        ir.disableIRIn();
        err = "no IR signal in " + String(timeoutSec) + "s";
        return "";
    }

    // Same confirmation the IR Read page gives: a code landed, so the capture
    // is audible even when the user is looking at the remote, not the panel.
    soundPlay(CUE_READ);

    const uint16_t len = getCorrectedRawLength(&results);
    uint16_t *raw = resultToRawArray(&results);
    ir.disableIRIn();

    if (raw == nullptr || len == 0) {
        if (raw != nullptr) delete[] raw;
        err = "empty capture";
        return "";
    }

    const String proto = protocolName(results);
    const uint16_t te = estimateTe(raw, len);

    uint16_t *snapped = (uint16_t *)heap_caps_malloc((size_t)len * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (snapped == nullptr) {
        delete[] raw;
        err = "out of memory";
        return "";
    }

    uint16_t explainedCount = 0;
    for (uint16_t i = 0; i < len; i++) {
        bool explained = false;
        snapped[i] = snapTo(raw[i], te, explained);
        if (explained) explainedCount++;
    }

    // A repeat frame starts after a gap many units long; counting those says how
    // many frames were learned without trusting any one protocol's frame length.
    uint16_t frames = 1;
    if (te > 0) {
        for (uint16_t i = 1; i < len; i += 2) {
            if (raw[i] > (uint16_t)(te * 10) && frames < 99) frames++;
        }
    }

    const uint32_t rawBytes = (uint32_t)len * sizeof(uint16_t);
    const uint32_t modelBytes = (uint32_t)len + 6; // one unit-multiple byte each + header
    const int fit = len ? (int)((uint32_t)explainedCount * 100 / len) : 0;

    String out = "irnorm: " + proto;
    if (results.decode_type != decode_type_t::UNKNOWN) out += " " + String(results.bits) + " bits";
    out += ", " + String(len) + " marks/spaces, " + String(frames) + " frame(s)\n";
    out += "  te " + String(te) + " us, model fit " + String(fit) + "% (" + String(len - explainedCount) +
           " durations kept literal)\n";
    out += "  compact form " + String(modelBytes) + " B vs " + String(rawBytes) + " B raw (" +
           String(rawBytes ? (uint32_t)modelBytes * 100 / rawBytes : 0) + "%)\n";
    // The receiver is a demodulator: it strips the carrier, so 38 kHz here is the
    // band this hardware answers to, not a measurement of the remote's carrier.
    out += "  carrier 38 kHz (receiver band, not measured)\n";

    if (save) {
        String why;
        bool verified = verify(ir, snapped, len, why);
        bool echoAbsent = !verified && why.indexOf("no echo") >= 0;
        if (!verified && !echoAbsent) {
            heap_caps_free(snapped);
            delete[] raw;
            err = "loopback refused save: " + why;
            return "";
        }
        out += verified ? "  loopback ok (re-received and matched)\n"
                        : "  loopback unverified (no echo received; hardware loopback path absent)\n";
        FS *fs = nullptr;
        if (setupSdCard()) fs = &SD;
        else if (checkLittleFsSize()) fs = &LittleFS;
        if (fs == nullptr) {
            heap_caps_free(snapped);
            delete[] raw;
            err = "no storage (SD card or LittleFS)";
            return "";
        }
        if (!fs->exists("/BruceIR")) fs->mkdir("/BruceIR");
        const String path = "/BruceIR/NORM_" + proto + "_" + String((uint32_t)(millis() % 1000)) + ".ir";

        String content;
        content.reserve((uint32_t)len * 6 + 320);
        content += "Filetype: Bruce IR File\n";
        content += "Version: 1\n";
        content += "#\n";
        content += "# normalized: te=" + String(te) + " us, " + proto + ", frames " + String(frames) + ", fit " +
                   String(fit) + "%\n";
        content += verified ? "# loopback: matched\n" : "# loopback: unverified (no echo)\n";
        content += "name: Normalized " + proto + "\n";
        content += "type: raw\n";
        content += "frequency: 38000\n";
        content += "duty_cycle: 0.33\n";
        content += "data: ";
        for (uint16_t i = 0; i < len; i++) {
            content += String(snapped[i]);
            content += " ";
        }
        content += "\n#\n";

        File file = fs->open(path, FILE_WRITE);
        if (!file) {
            heap_caps_free(snapped);
            delete[] raw;
            err = "cannot write " + path;
            return "";
        }
        file.print(content);
        file.close();
        out += "  saved " + path + " on " + String(fs == &SD ? "SD" : "LittleFS") + "\n";
    }

    heap_caps_free(snapped);
    delete[] raw;
    return out;
}

void menu() {
    // One line so a serial session can tell this page apart from the suite menu
    // it was opened from (the JS suite reaches it through ir.normalizeMenu()).
    Serial.println("irnorm: page open");
    String v = num_keyboard("10", 2, "Listen (s):");
    if (v == "\x1B") {
        Serial.println("irnorm: cancelled");
        return;
    }
    int seconds = v.toInt();
    if (seconds < 1) seconds = 1;
    Serial.println("irnorm: listening " + String(seconds) + "s");

    String err;
    const String report = capture(seconds, true, err);
    // The page shows this in a text area, which never reaches the USB mirror.
    // Echo it once so a serial session can confirm the capture really ran (and
    // whether it heard something) without looking at the panel.
    Serial.println(report.length() ? report : ("irnorm: ERR: " + err));
    ScrollableTextArea area = ScrollableTextArea("IR Normalize");
    area.fromString(report.length() ? report : ("ERR: " + err));
    area.show();
    // ScrollableTextArea marks "leave the page" by setting returnToMenu. This
    // page now lives inside the IR Suite script, where that flag means "stop
    // the interpreter" - it must stay false so the suite menu comes back.
    returnToMenu = false;
}

} // namespace IrNorm

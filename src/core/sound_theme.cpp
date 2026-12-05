#include "sound_theme.h"
#include "config.h"
#include "globals.h" // the bruceConfig instance the settings live in
#include "modules/others/audio.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <math.h>

// One cue is a short run of notes, played by playCueSequence() as a single
// waveform so the lengths and gaps written here are the ones actually heard.
// `level` is the note's own balance inside the cue (0-100), NOT a volume
// setting: loudness comes from bruceConfig.soundVolume alone, read at play
// time, so there is one volume in the firmware and no second gain hiding here.
static const AudioCueNote VANDETA_CUES[CUE_COUNT][4] = {
    /* SELECT     */ {{1800, 30, 0, 80}, {2600, 45, 0, 80}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* BACK       */ {{1200, 45, 0, 70}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* NAV_TICK   */ {{2400, 12, 0, 65}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* ERROR      */ {{420, 90, 40, 85}, {300, 130, 0, 85}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* REC_START  */ {{1500, 40, 6, 75}, {2000, 45, 0, 75}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* REC_STOP   */ {{2000, 40, 6, 75}, {1500, 45, 0, 75}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* TRACKER    */ {{1200, 55, 12, 70}, {1600, 55, 12, 78}, {2100, 80, 0, 88}, {0, 0, 0, 0}},
    /* REMOTE_ID  */ {{2600, 65, 45, 88}, {2600, 65, 45, 88}, {3200, 110, 0, 88}, {0, 0, 0, 0}},
    /* SUSPECT    */ {{700, 110, 50, 82}, {520, 160, 0, 88}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    // Two crisp rising notes: short enough to land between two IR frames or two
    // tag polls, and clearly different from SELECT so a capture is audible
    // without looking at the screen.
    /* READ       */ {{2200, 26, 3, 80}, {3000, 38, 0, 90}, {0, 0, 0, 0}, {0, 0, 0, 0}},
};

// MOMENTUM is the Flipper/Momentum notification voice, not a set of invented
// high clicks. These are the notes from Momentum's notification_messages.c:
// success = C5 E5 G5 C6 at 50 ms each, error = C5 twice at 100 ms separated by
// a 100 ms pause, semi-success = C4 E4 G4 C5. The cue player sends one waveform
// per cue now, so those 50 ms notes really are 50 ms: the old 120 ms floor
// stretched the 200 ms success chirp to about 640 ms, which is why it sounded
// like a different device.
//
// Second pass on the "sounds broken" report: the notes were right, the joins
// were not. Four 50 ms notes with no gap are one continuous tone to this
// speaker - the phase restarts, the envelope closes and opens again 50 times a
// second, and the result reads as a buzz with dropped notes rather than a
// chirp. 60 ms notes with an 8 ms gap make each note a separate, audible blip,
// and the level is pulled back ~10 % because the small speaker distorts near
// full scale (which is heard as "buggy", not "loud").
static const AudioCueNote MOMENTUM_CUES[CUE_COUNT][4] = {
    /* SELECT     */ {{523, 60, 8, 78}, {659, 60, 8, 78}, {784, 60, 8, 82}, {1047, 60, 0, 84}}, // success
    /* BACK       */ {{262, 60, 8, 72}, {330, 60, 8, 72}, {392, 60, 8, 76}, {523, 60, 0, 80}},  // semi-success
    /* NAV_TICK   */ {{1047, 14, 0, 62}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},             // click
    /* ERROR      */ {{523, 110, 90, 78}, {523, 110, 0, 82}, {0, 0, 0, 0}, {0, 0, 0, 0}},      // error
    /* REC_START  */ {{523, 60, 8, 78}, {659, 60, 8, 78}, {784, 60, 8, 82}, {1047, 60, 0, 84}}, // success
    /* REC_STOP   */ {{1047, 60, 8, 78}, {784, 60, 8, 78}, {523, 80, 0, 80}, {0, 0, 0, 0}},     // G5 E5 C5
    /* TRACKER    */ {{523, 60, 8, 78}, {659, 60, 8, 78}, {784, 60, 8, 82}, {1047, 60, 0, 84}}, // success
    /* REMOTE_ID  */ {{1047, 65, 25, 74}, {784, 65, 25, 74}, {1047, 95, 0, 80}, {0, 0, 0, 0}},  // C6 G5 C6
    /* SUSPECT    */ {{523, 110, 90, 78}, {523, 110, 0, 82}, {0, 0, 0, 0}, {0, 0, 0, 0}},      // error
    /* READ       */ {{523, 60, 8, 78}, {659, 60, 0, 82}, {0, 0, 0, 0}, {0, 0, 0, 0}},          // C5 E5
};

// CLASSIC is the blip this firmware made before the theme existed: a single
// 5000 Hz note per event, so turning it on is exactly the old behaviour.
static const AudioCueNote CLASSIC_CUES[CUE_COUNT][4] = {
    /* SELECT     */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* BACK       */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* NAV_TICK   */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* ERROR      */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* REC_START  */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* REC_STOP   */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* TRACKER    */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* REMOTE_ID  */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* SUSPECT    */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    /* READ       */ {{5000, 50, 0, 100}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
};

// 8 KB: the cue task sits inside ESP8266Audio's generator loop, and the measured
// high-water mark on the board was already 2.6 KB of 4 KB - too close to the
// edge to leave alone.
static const uint32_t TASK_STACK = 8192;
// The cue must feed I2S every millisecond, and the Wi-Fi driver on core 0 runs
// at priority 23: a burst there held the old core-0/priority-1 cue task off the
// CPU long enough for its 26 ms DMA ring to run dry (measured: the 360 ms ERROR
// cue took 404 ms and the 420 ms SUSPECT cue 517 ms with Wi-Fi up - audible
// gaps). Core 1 carries the UI loop (priority 1), so priority 2 keeps the cue
// fed and still yields the core between the generator's 1 ms sleeps.
static const UBaseType_t TASK_PRIORITY = 2;
static const BaseType_t TASK_CORE = 1;

// A cue owns its task for the cue's length and gives it back afterwards. The
// task used to live for the whole boot: its stack, TCB and queue measured
// 9,412 B of internal DRAM on the board (78,767 free before the first cue,
// 69,355 after it, flat afterwards), and that permanent 9 KB is what left the
// updater with ~19 KB of internal DRAM once Wi-Fi was up. Every update after a
// menu had beeped once then failed on RAM - the same shortage that makes the
// cues themselves skip when the DMA block runs out.
static volatile bool cueInFlight = false;
static portMUX_TYPE cueFlagMux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE suppressMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t suppressDepth = 0;
// When the outermost push happened. Every push/pop pair in the tree is balanced,
// but one early return inside a transmit path is enough to leave the whole
// firmware silent until the next reboot - and silence is impossible to diagnose
// from the outside. A suppression older than this is treated as stale and
// dropped: no transmission lasts 15 s, so a genuine one is never cut short.
static uint32_t suppressSince = 0;
static const uint32_t SUPPRESS_STALE_MS = 15000;

// Linear amplitude looks like a broken control at the bottom of the range: the
// first few steps of a 10-100 % list are 2 % apart in amplitude and nobody can
// hear that. This curve spreads the steps out and the floor keeps 10 % audible
// on a small speaker in a noisy room. It reads soundVolume, it never stores it.
static float volumeCurve(int volumePercent) {
    if (volumePercent <= 0) return 0.0f;
    if (volumePercent > 100) volumePercent = 100;
    float linear = volumePercent / 100.0f;
    float shaped = powf(linear, 1.6f);
    if (shaped < 0.05f) shaped = 0.05f; // floor, not silence
    return shaped;
}

bool soundIsSuppressed() {
    bool stale = false;
    portENTER_CRITICAL(&suppressMux);
    if (suppressDepth > 0 && (millis() - suppressSince) > SUPPRESS_STALE_MS) {
        suppressDepth = 0; // a push whose pop never ran: do not stay muted
        stale = true;
    }
    uint8_t depth = suppressDepth;
    portEXIT_CRITICAL(&suppressMux);
    if (stale) Serial.println("sound: stale suppression cleared");
    return depth > 0;
}

void soundSuppressPush() {
    portENTER_CRITICAL(&suppressMux);
    if (suppressDepth == 0) suppressSince = millis();
    if (suppressDepth < 255) suppressDepth++;
    portEXIT_CRITICAL(&suppressMux);
}

void soundSuppressPop() {
    portENTER_CRITICAL(&suppressMux);
    if (suppressDepth > 0) suppressDepth--;
    portEXIT_CRITICAL(&suppressMux);
}

const char *soundThemeName(int theme) {
    switch (theme) {
        case SOUND_THEME_VANDETA: return "VANDETA";
        case SOUND_THEME_CLASSIC: return "CLASSIC";
        case SOUND_THEME_MOMENTUM: return "MOMENTUM";
        case SOUND_THEME_OFF: return "OFF";
        default: return "VANDETA";
    }
}

// A theme-wide pitch trim, applied to every note of the cue at play time. The
// tables above stay the written melody (their values are the Flipper notes and
// the old 5 kHz blip), and a pack is lowered as a set so the intervals between
// its notes do not change. CLASSIC was a 5 kHz blip: it is the top of the
// speaker's range and reads as a hiss more than a note, so it plays an octave-
// and-a-bit lower. VANDETA sits a little lower too - the high 2.6/3.2 kHz pips
// were the ones that sounded thin on the T-Embed's small speaker. MOMENTUM stays
// as it is: those are the actual Flipper notes.
static float cuePitchTrim(int theme) {
    switch (theme) {
        // Measured by ear on the T-Embed speaker: 0.70 still read as a hiss
        // rather than a note, 0.55 (5000 -> 2750 Hz) is the same blip an
        // octave lower and sits in the band the little speaker actually
        // reproduces. Vandeta drops a little further too (0.85 -> 0.72, ~4.5
        // semitones): its 2.6/3.2 kHz pips were the thin ones.
        case SOUND_THEME_CLASSIC: return 0.55f;  // 5000 -> 2750 Hz
        case SOUND_THEME_MOMENTUM: return 0.95f;
        default: return 0.72f;                   // Vandeta pack, ~4.5 semitones down
    }
}

// Everything that must be true for a cue to be heard, re-checked before every
// note: the user can mute or change the theme while a cue is running.
static bool cueAllowed() {
    if (!bruceConfig.soundEnabled) return false;
    if (bruceConfig.soundTheme == SOUND_THEME_OFF) return false;
    if (soundIsSuppressed()) return false;
#if defined(HAS_NS4168_SPKR)
    if (isAudioPlaying()) return false; // the player owns the codec
#endif
    return true;
}

static void soundTask(void *arg) {
    const uint8_t cue = (uint8_t)(uintptr_t)arg;
    if (cue < CUE_COUNT && cueAllowed()) {
        const AudioCueNote *notes;
        switch (bruceConfig.soundTheme) {
            case SOUND_THEME_CLASSIC: notes = CLASSIC_CUES[cue]; break;
            case SOUND_THEME_MOMENTUM: notes = MOMENTUM_CUES[cue]; break;
            default: notes = VANDETA_CUES[cue]; break;
        }

        int count = 0;
        while (count < 4 && notes[count].freq != 0) count++;

#if defined(HAS_NS4168_SPKR)
        // One waveform for the whole cue: one I2S start and one drain, so a
        // 50 ms note is 50 ms and the next note starts on time. Blocks for the
        // cue's length, which is why it runs on this task and not in a caller.
        if (count > 0) {
            playCueSequence(
                notes, count, volumeCurve(bruceConfig.soundVolume), cuePitchTrim(bruceConfig.soundTheme)
            );
        }
#elif defined(BUZZ_PIN)
        for (int i = 0; i < count; i++) {
            if (!cueAllowed()) break; // muted or a radio started mid-cue
            // tone(BUZZ_PIN,...) has no gain, so the level is ignored on these
            // boards. Do not fake one by shortening the note. The pitch trim is
            // applied here too, or a buzzer board would keep the old tuning.
            tone(BUZZ_PIN, (unsigned)(notes[i].freq * cuePitchTrim(bruceConfig.soundTheme)), notes[i].ms);
            vTaskDelay(pdMS_TO_TICKS(notes[i].ms));
            if (notes[i].gap) vTaskDelay(pdMS_TO_TICKS(notes[i].gap));
        }
#else
        (void)notes;
        (void)count;
#endif
    }

    // Hand the stack back with the task itself: it is only borrowed for the
    // length of one cue, and the update path needs it once Wi-Fi is up.
    portENTER_CRITICAL(&cueFlagMux);
    cueInFlight = false;
    portEXIT_CRITICAL(&cueFlagMux);
    vTaskDelete(nullptr);
}

void soundPlay(SoundCue cue) {
    if (cue >= CUE_COUNT) return;
    if (!bruceConfig.soundEnabled || bruceConfig.soundTheme == SOUND_THEME_OFF) return;
    if (soundIsSuppressed()) return;

    // One cue at a time, on a task that exists only while the cue plays. A cue
    // that arrives while one is playing is dropped: late feedback is worse than
    // none, and a fast scroll only needs some of the ticks to be heard.
    portENTER_CRITICAL(&cueFlagMux);
    if (cueInFlight) {
        portEXIT_CRITICAL(&cueFlagMux);
        return;
    }
    cueInFlight = true;
    portEXIT_CRITICAL(&cueFlagMux);

    if (xTaskCreatePinnedToCore(
            soundTask, "soundCue", TASK_STACK, (void *)(uintptr_t)cue, TASK_PRIORITY, nullptr, TASK_CORE
        ) != pdPASS) {
        // No cue is better than a stuck flag: clear it so the next one may try.
        portENTER_CRITICAL(&cueFlagMux);
        cueInFlight = false;
        portEXIT_CRITICAL(&cueFlagMux);
    }
}

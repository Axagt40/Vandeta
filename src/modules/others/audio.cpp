#include "audio.h"
#include "core/mykeyboard.h"

#if __has_include(<M5Unified.h>)
#include <M5Unified.h>
#endif

#if defined(HAS_NS4168_SPKR)
#include "AudioFileSourceFunction.h"
#include "AudioGeneratorAAC.h"
#include "AudioGeneratorFLAC.h"
#include "AudioGeneratorMIDI.h"
#include "AudioGeneratorMP3.h"
#include "AudioGeneratorWAV.h"
#include "AudioOutputI2SNoDAC.h"
#include <ESP8266Audio.h>
#include <ESP8266SAM.h>
// stack, and it caches that clip on whichever filesystem is mounted.
#include "core/sd_functions.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <vector>

void _setup_codec_speaker(bool enable) __attribute__((weak));
void _setup_codec_speaker(bool enable) {}

// Volume control constants
static const float AUDIO_VOLUME_SCALE = 0.1f;
static const float AUDIO_VOLUME_MAX = 100.0f;
// The UI cues are single short notes that have to be heard over a room, and
// the stock 0.1 scale made them ~-26 dBFS: measurable on the I2S line, inaudible
// on the T-Embed's small speaker. The cue path scales its own level by this
// instead (0.5 * the note's balance), so a cue is clearly louder than the old
// blip while a square wave at the top of the volume list still does not clip.
static const float AUDIO_CUE_SCALE = 0.9f;

// Task configuration
static const uint32_t AUDIO_TASK_STACK_SIZE = 16384; // 16KB - increased for complex MP3 files
static const UBaseType_t AUDIO_TASK_PRIORITY = 1;
static const BaseType_t AUDIO_TASK_CORE = 1; // Core 1

// ===== ASYNC PLAYBACK STATE =====
struct AudioPlayerState {
    // Playback objects
    AudioGenerator *generator;
    AudioFileSource *source;
    AudioOutputI2S *output;

    // State management
    PlaybackState state;
    PlaybackMode mode;
    String currentFile;

    // Control flags (volatile for thread safety)
    volatile bool stopRequested;
    volatile bool pauseRequested;
    volatile bool volumeChanged;
    volatile uint8_t newVolume;
    float currentGain; // Store current gain for pause fade

    // Timing info
    unsigned long startTime;
    unsigned long pausedTime;
    unsigned long totalPausedDuration;

    // Task handle
    TaskHandle_t taskHandle;

    // Mutex for thread safety
    SemaphoreHandle_t mutex;

    AudioPlayerState()
        : generator(nullptr), source(nullptr), output(nullptr), state(PLAYBACK_IDLE), mode(PLAYBACK_BLOCKING),
          currentFile(""), stopRequested(false), pauseRequested(false), volumeChanged(false), newVolume(0),
          currentGain(1.0f), startTime(0), pausedTime(0), totalPausedDuration(0), taskHandle(nullptr),
          mutex(nullptr) {
        mutex = xSemaphoreCreateMutex();
    }

    ~AudioPlayerState() {
        // Ensure task is stopped before destruction
        if (taskHandle != nullptr) {
            stopRequested = true;
            // Wait with timeout
            for (int i = 0; i < 200; i++) { // 2 seconds max
                if (taskHandle == nullptr) break;
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }

        cleanup();

        if (mutex) {
            vSemaphoreDelete(mutex);
            mutex = nullptr;
        }
    }

    void cleanup() {
        if (generator) {
            if (generator->isRunning()) { generator->stop(); }
            delete generator;
            generator = nullptr;
        }
        if (source) {
            source->close();
            delete source;
            source = nullptr;
        }
        if (output) {
            output->stop();
            delete output;
            output = nullptr;
        }
    }

    bool lock(TickType_t timeout = portMAX_DELAY) {
        if (mutex) { return xSemaphoreTake(mutex, timeout) == pdTRUE; }
        return false;
    }

    void unlock() {
        if (mutex) { xSemaphoreGive(mutex); }
    }
};

// Global player state
static AudioPlayerState *g_audioPlayer = nullptr;

// Initialize player state
static void initAudioPlayer() {
    if (!g_audioPlayer) { g_audioPlayer = new AudioPlayerState(); }
}

// Internal helper - unified audio output creation
static AudioOutputI2S *createConfiguredAudioOutput() {
    AudioOutputI2S *audioout = new AudioOutputI2S();

    if (!audioout) {
        Serial.println("ERROR: AudioOutputI2S allocation failed");
        return nullptr;
    }

    audioout->SetPinout(BCLK, WCLK, DOUT, MCLK);
    audioout->SetGain(bruceConfig.soundVolume / AUDIO_VOLUME_MAX);

    return audioout;
}

// Helper to validate file existence
static bool validateAudioFile(FS *fs, const String &filepath) {
    if (!fs) {
        Serial.println("ERROR: Invalid filesystem pointer");
        return false;
    }

    if (!fs->exists(filepath.c_str())) {
        Serial.print("ERROR: Audio file not found: ");
        Serial.println(filepath);
        return false;
    }

    File file = fs->open(filepath.c_str(), "r");
    if (!file) {
        Serial.println("ERROR: Cannot open audio file");
        return false;
    }

    bool isFile = !file.isDirectory();
    size_t fileSize = file.size();
    file.close();

    if (!isFile) {
        Serial.println("ERROR: Path is a directory, not a file");
        return false;
    }

    if (fileSize == 0) {
        Serial.println("ERROR: Audio file is empty");
        return false;
    }

    return true;
}

// ===== ASYNC PLAYBACK TASK =====
static void audioPlaybackTask(void *parameter) {
    if (!g_audioPlayer) {
        vTaskDelete(NULL);
        return;
    }

    AudioPlayerState *player = g_audioPlayer;

    Serial.println("Audio playback task started");

    // Main playback loop
    while (player->generator && player->generator->isRunning()) {
        // Check for stop request (prioritized check)
        if (player->stopRequested) {
            Serial.println("Stop requested");
            break;
        }

        // Check for pause request
        if (player->pauseRequested) {
            if (player->lock(pdMS_TO_TICKS(100))) {
                if (player->state == PLAYBACK_PLAYING) {
                    // Fade out volume to prevent pop/crackling
                    for (int i = 10; i >= 0; i--) {
                        player->output->SetGain(player->currentGain * i / 10.0f);
                        vTaskDelay(pdMS_TO_TICKS(8));
                    }

                    // Stop I2S output to prevent buffer loop
                    player->output->stop();

                    player->state = PLAYBACK_PAUSED;
                    player->pausedTime = millis();
                    Serial.println("Playback paused - I2S stopped");
                } else if (player->state == PLAYBACK_PAUSED) {
                    // Restart I2S output
                    if (!player->output->begin()) {
                        Serial.println("ERROR: Failed to restart I2S output");
                        player->pauseRequested = false;
                        player->unlock();
                        break; // Exit task if can't restart
                    }

                    // Restore volume with fade in
                    for (int i = 0; i <= 10; i++) {
                        player->output->SetGain(player->currentGain * i / 10.0f);
                        vTaskDelay(pdMS_TO_TICKS(8));
                    }

                    player->state = PLAYBACK_PLAYING;
                    player->totalPausedDuration += millis() - player->pausedTime;
                    Serial.println("Playback resumed - I2S restarted");
                }
                player->pauseRequested = false;
                player->unlock();
            }
        }

        // Check for volume change request
        if (player->volumeChanged && player->output) {
            if (player->lock(pdMS_TO_TICKS(50))) {
                player->currentGain = player->newVolume / AUDIO_VOLUME_MAX;
                player->output->SetGain(player->currentGain);
                player->volumeChanged = false;
                player->unlock();
                Serial.print("Volume changed to: ");
                Serial.println(player->newVolume);
            }
        }

        // Only loop generator when not paused
        if (player->state == PLAYBACK_PLAYING) {
            if (!player->generator->loop()) {
                Serial.println("Generator loop ended");
                break;
            }
        } else {
            // Paused - yield to prevent busy waiting
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        // Yield to prevent watchdog timeout
        taskYIELD();
    }

    // Cleanup after playback
    Serial.println("Audio playback task ending");

    // Use timeout on lock to prevent deadlock
    if (player->lock(pdMS_TO_TICKS(1000))) {
        player->state = PLAYBACK_STOPPING;

        if (player->output) player->output->stop();
        if (player->source) player->source->close();

        player->cleanup();
        player->state = PLAYBACK_IDLE;
        player->currentFile = "";

        // Clear task handle BEFORE unlocking
        player->taskHandle = nullptr;

        player->unlock();
    } else {
        // Couldn't acquire lock - force cleanup anyway
        Serial.println("WARNING: Force cleanup without lock");
        player->taskHandle = nullptr;
    }

    _setup_codec_speaker(false);

    // Delete task (must be last operation)
    vTaskDelete(NULL);
}
// ===== PUBLIC API IMPLEMENTATION =====

bool stopAudioPlayback() {
    initAudioPlayer();

    if (!g_audioPlayer) return false;

    // Quick check without lock
    if (g_audioPlayer->state == PLAYBACK_IDLE) { return false; }

    // Signal stop
    g_audioPlayer->stopRequested = true;

    // Wait for task to finish with timeout (2 seconds)
    unsigned long startWait = millis();
    while (g_audioPlayer->taskHandle != nullptr && (millis() - startWait) < 2000) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    // Force cleanup if timeout
    if (g_audioPlayer->taskHandle != nullptr) {
        Serial.println("WARNING: Stop timeout - forcing cleanup");
        if (g_audioPlayer->lock(pdMS_TO_TICKS(500))) {
            g_audioPlayer->cleanup();
            g_audioPlayer->state = PLAYBACK_IDLE;
            g_audioPlayer->taskHandle = nullptr;
            g_audioPlayer->unlock();
        }
    }

    return true;
}

bool pauseAudioPlayback() {
    initAudioPlayer();

    if (!g_audioPlayer) return false;

    PlaybackState currentState = g_audioPlayer->state;
    if (currentState != PLAYBACK_PLAYING && currentState != PLAYBACK_PAUSED) { return false; }

    g_audioPlayer->pauseRequested = true;

    return true;
}

bool isAudioPlaying() {
    initAudioPlayer();

    if (!g_audioPlayer) return false;

    PlaybackState state = g_audioPlayer->state;
    if (state != PLAYBACK_PLAYING && state != PLAYBACK_PAUSED) return false;

    // The state alone is not proof: a playback task that failed to start, was
    // aborted, or exited on its own left PLAYBACK_PLAYING behind with no task
    // and no generator. `soundPlay()` asks this question before every cue, so
    // one such leftover muted the whole UI (including the IR capture chirp)
    // until the next reboot. Require a live task, and a running generator while
    // the state claims to be playing.
    if (g_audioPlayer->taskHandle == nullptr) return false;
    if (state == PLAYBACK_PLAYING) {
        AudioGenerator *gen = g_audioPlayer->generator;
        if (gen == nullptr || !gen->isRunning()) return false;
    }
    return true;
}

AudioPlaybackInfo getAudioPlaybackInfo() {
    initAudioPlayer();

    AudioPlaybackInfo info;
    info.state = PLAYBACK_IDLE;
    info.currentFile = "";
    info.duration = 0;
    info.position = 0;
    info.volume = bruceConfig.soundVolume;
    info.isAsyncMode = false;

    if (!g_audioPlayer) return info;

    if (g_audioPlayer->lock(pdMS_TO_TICKS(100))) {
        info.state = g_audioPlayer->state;
        info.currentFile = g_audioPlayer->currentFile;
        info.volume = bruceConfig.soundVolume;
        info.isAsyncMode = (g_audioPlayer->mode == PLAYBACK_ASYNC);

        // Calculate position
        if (g_audioPlayer->state == PLAYBACK_PLAYING) {
            info.position = millis() - g_audioPlayer->startTime - g_audioPlayer->totalPausedDuration;
        } else if (g_audioPlayer->state == PLAYBACK_PAUSED) {
            info.position =
                g_audioPlayer->pausedTime - g_audioPlayer->startTime - g_audioPlayer->totalPausedDuration;
        }

        g_audioPlayer->unlock();
    }

    return info;
}

void setAudioPlaybackVolume(uint8_t volume) {
    if (volume > 100) volume = 100;

    // Update config
    bruceConfig.setSoundVolume(volume);

    initAudioPlayer();

    // If playing, signal volume change to task
    if (g_audioPlayer && g_audioPlayer->state != PLAYBACK_IDLE) {
        g_audioPlayer->newVolume = volume;
        g_audioPlayer->volumeChanged = true;
    }
}

// ===== HELPER: Start async playback task =====
static bool startAsyncPlayback(
    AudioGenerator *generator, AudioFileSource *source, AudioOutputI2S *output, const String &filename
) {
    initAudioPlayer();

    if (!g_audioPlayer->lock(pdMS_TO_TICKS(1000))) {
        Serial.println("ERROR: Could not acquire lock for async playback");
        delete generator;
        delete source;
        delete output;
        _setup_codec_speaker(false);
        return false;
    }

    // Set up state
    g_audioPlayer->generator = generator;
    g_audioPlayer->source = source;
    g_audioPlayer->output = output;
    g_audioPlayer->state = PLAYBACK_PLAYING;
    g_audioPlayer->mode = PLAYBACK_ASYNC;
    g_audioPlayer->currentFile = filename;
    g_audioPlayer->stopRequested = false;
    g_audioPlayer->pauseRequested = false;
    g_audioPlayer->volumeChanged = false;
    g_audioPlayer->currentGain = bruceConfig.soundVolume / AUDIO_VOLUME_MAX; // Store initial gain
    g_audioPlayer->startTime = millis();
    g_audioPlayer->pausedTime = 0;
    g_audioPlayer->totalPausedDuration = 0;

    g_audioPlayer->unlock();

    // Create task
    BaseType_t result = xTaskCreatePinnedToCore(
        audioPlaybackTask,
        "AudioPlayback",
        AUDIO_TASK_STACK_SIZE,
        NULL,
        AUDIO_TASK_PRIORITY,
        &g_audioPlayer->taskHandle,
        AUDIO_TASK_CORE
    );

    if (result != pdPASS || !g_audioPlayer->taskHandle) {
        Serial.println("ERROR: Failed to create playback task");

        // Cleanup on failure
        if (g_audioPlayer->lock(pdMS_TO_TICKS(500))) {
            g_audioPlayer->cleanup();
            g_audioPlayer->state = PLAYBACK_IDLE;
            g_audioPlayer->taskHandle = nullptr;
            g_audioPlayer->unlock();
        }

        _setup_codec_speaker(false);
        return false;
    }

    return true;
}

// ===== CORE PLAYBACK FUNCTIONS =====

bool playAudioFile(FS *fs, String filepath, PlaybackMode mode) {
    if (!bruceConfig.soundEnabled) return false;

    if (!validateAudioFile(fs, filepath)) { return false; }

    // Stop any current playback
    if (isAudioPlaying()) { stopAudioPlayback(); }

    _setup_codec_speaker(true);

    AudioFileSource *source = new AudioFileSourceFS(*fs, filepath.c_str());
    if (!source) {
        Serial.println("ERROR: Failed to create audio source");
        _setup_codec_speaker(false);
        return false;
    }

    AudioOutputI2S *audioout = createConfiguredAudioOutput();
    if (!audioout) {
        delete source;
        _setup_codec_speaker(false);
        return false;
    }

    AudioGenerator *generator = NULL;

    filepath.toLowerCase();
    if (filepath.endsWith(".txt") || filepath.endsWith(".rtttl")) generator = new AudioGeneratorRTTTL();
    else if (filepath.endsWith(".wav")) generator = new AudioGeneratorWAV();
    else if (filepath.endsWith(".mod")) generator = new AudioGeneratorMOD();
    else if (filepath.endsWith(".opus")) generator = new AudioGeneratorOpus();
    else if (filepath.endsWith(".aac")) generator = new AudioGeneratorAAC();
    else if (filepath.endsWith(".flac")) generator = new AudioGeneratorFLAC();
    else if (filepath.endsWith(".mp3")) {
        generator = new AudioGeneratorMP3();
        source = new AudioFileSourceID3(source);
    }

    if (!generator) {
        Serial.println("ERROR: Unsupported audio format");
        delete source;
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    if (!generator->begin(source, audioout)) {
        Serial.println("ERROR: Failed to begin audio playback");
        delete generator;
        delete source;
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    // === BLOCKING MODE ===
    if (mode == PLAYBACK_BLOCKING) {
        Serial.println("Start audio (blocking)");

        while (generator->isRunning()) {
            if (!generator->loop() || check(AnyKeyPress)) { generator->stop(); }
            vTaskDelay(pdMS_TO_TICKS(1));
        }

        audioout->stop();
        source->close();
        Serial.println("Stop audio");

        delete generator;
        delete source;
        delete audioout;

        _setup_codec_speaker(false);
        return true;
    }

    // === ASYNC MODE ===
    Serial.println("Start audio (async)");
    return startAsyncPlayback(generator, source, audioout, filepath);
}

bool playAudioRTTTLString(String song, PlaybackMode mode) {
    if (!bruceConfig.soundEnabled) return false;

    song.trim();
    if (song == "") {
        Serial.println("ERROR: Empty RTTTL string");
        return false;
    }

    if (isAudioPlaying()) { stopAudioPlayback(); }

    _setup_codec_speaker(true);

    AudioOutputI2S *audioout = createConfiguredAudioOutput();
    if (!audioout) {
        _setup_codec_speaker(false);
        return false;
    }

    AudioGenerator *generator = new AudioGeneratorRTTTL();
    if (!generator) {
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    AudioFileSource *source = new AudioFileSourcePROGMEM(song.c_str(), song.length());
    if (!source) {
        delete generator;
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    if (!generator->begin(source, audioout)) {
        Serial.println("ERROR: Failed to begin RTTTL playback");
        delete generator;
        delete source;
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    // === BLOCKING MODE ===
    if (mode == PLAYBACK_BLOCKING) {
        Serial.println("Start RTTTL (blocking)");

        while (generator->isRunning()) {
            if (!generator->loop() || check(AnyKeyPress)) { generator->stop(); }
            vTaskDelay(pdMS_TO_TICKS(1));
        }

        audioout->stop();
        source->close();
        Serial.println("Stop audio");

        delete generator;
        delete source;
        delete audioout;

        _setup_codec_speaker(false);
        return true;
    }

    // === ASYNC MODE ===
    Serial.println("Start RTTTL (async)");
    return startAsyncPlayback(generator, source, audioout, "RTTTL");
}
bool tts(String text, PlaybackMode mode) {
    if (!bruceConfig.soundEnabled) return false;

    text.trim();
    if (text == "") {
        Serial.println("ERROR: Empty TTS text");
        return false;
    }

    // TTS is always blocking - ESP8266SAM doesn't support async playback
    if (mode == PLAYBACK_ASYNC) { Serial.println("WARNING: TTS doesn't support async mode, using blocking"); }

    // Stop any current playback
    if (isAudioPlaying()) { stopAudioPlayback(); }

    _setup_codec_speaker(true);

    AudioOutputI2S *audioout = createConfiguredAudioOutput();
    if (!audioout) {
        _setup_codec_speaker(false);
        return false;
    }

    if (!audioout->begin()) {
        Serial.println("ERROR: Failed to initialize audio output for TTS");
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    ESP8266SAM *sam = new ESP8266SAM;
    if (!sam) {
        delete audioout;
        _setup_codec_speaker(false);
        return false;
    }

    // TTS synthesis (always blocking)
    sam->Say(audioout, text.c_str());

    delete sam;
    delete audioout;

    _setup_codec_speaker(false);
    return true;
}

bool isAudioFile(const String &filepath) {
    return filepath.endsWith(".opus") || filepath.endsWith(".rtttl") || filepath.endsWith(".txt") ||
           filepath.endsWith(".wav") || filepath.endsWith(".mod") || filepath.endsWith(".mp3") ||
           filepath.endsWith(".aac") || filepath.endsWith(".flac");
}

// allowKeyAbort is false for callers on their own task (the sound-theme cue
// player): check(AnyKeyPress) there would consume the press the UI is waiting
// for - a beep must never eat a button.
// minMs/drainMs are optional. The cue player used to need a 120 ms floor here
// because it started one I2S session per note; it now sends a whole cue through
// playCueSequence() instead, so nothing asks for a floor any more. The modem
// still sends 1 ms FSK symbols through playTone() on this same function.
static void playToneInternal(
    unsigned int frequency, unsigned long duration, short waveType, float amplitude, bool allowKeyAbort,
    unsigned long minMs = 0, uint32_t drainMs = 0
) {
    if (!bruceConfig.soundEnabled) return;

    // I2S takes its DMA buffers from DMA-capable internal RAM. The library's
    // default is 5 x 2304 bytes plus descriptors, and AudioOutputI2S::begin()
    // ASSERTS when that block is gone - which rebooted the board when Start
    // attack queued the select cue while the run task and engine had taken the
    // heap. Cues ask for 3 x 768 bytes instead (SetBuffers below), so this
    // preflight only has to cover that plus the driver's own allocations.
    // A cue that cannot be played is not worth a reboot: skip it.
    const size_t dmaNeed = 3 * 768 + 1024;
    size_t dmaHave = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (dmaHave < dmaNeed) {
        Serial.printf("[AUDIO] tone skipped: DMA block %u < %u bytes\n", (unsigned)dmaHave, (unsigned)dmaNeed);
        return;
    }

    _setup_codec_speaker(true);

    if (frequency == 0 || duration == 0) {
        if (frequency == 0 && duration > 0) {
            delay(duration);
        }
        _setup_codec_speaker(false);
        return;
    }

    if (minMs != 0 && duration < minMs) duration = minMs;

    float hz = frequency;

    AudioOutputI2S *out = createConfiguredAudioOutput();
    if (!out) {
        _setup_codec_speaker(false);
        return;
    }

    // 3 x 768 B is the shape a 450 ms `beep` plays loudly on this board, so keep
    // it: six 1024-byte buffers made AudioGeneratorWAV::begin() fail outright
    // (the function source had already ended while the bigger block was being
    // primed) and every cue went silent. Length, not buffer size, was the bug.
    out->SetBuffers(3, 768);

    // 44.1 kHz mono, not the library default: AudioFileSourceFunction defaults to
    // 8000 Hz, where anything above 4 kHz folds back into the audible band. That
    // is why the cues sounded like they were playing "in a can" and the 5 kHz
    // CLASSIC blip had no note left in it.
    AudioFileSourceFunction *file = new AudioFileSourceFunction(duration / 1000.0, 1, 44100, 16);
    if (!file) {
        delete out;
        _setup_codec_speaker(false);
        return;
    }

    // `amplitude` arrives already scaled (see playTone/playToneAtLevel): one
    // place decides how loud a tone is, not two multiplying constants.
    float volumeScale = amplitude;
    if (volumeScale > 1.0f) volumeScale = 1.0f;
    if (volumeScale < 0.0f) volumeScale = 0.0f;

    if (waveType == 0) {
        file->addAudioGenerators([volumeScale, hz](const float time) {
            float v = (sin(hz * time) >= 0) ? 1.0f : -1.0f;
            v *= volumeScale;
            return v;
        });
    } else if (waveType == 1) {
        file->addAudioGenerators([volumeScale, hz](const float time) {
            float v = sin(TWO_PI * hz * time);
            v *= fmod(time, 1.f);
            v *= volumeScale;
            return v;
        });
    }

    AudioGeneratorWAV *wav = new AudioGeneratorWAV();
    if (!wav) {
        delete file;
        delete out;
        _setup_codec_speaker(false);
        return;
    }

    if (!wav->begin(file, out)) {
        Serial.printf("[AUDIO] begin failed: %u Hz %lu ms\n", frequency, duration);
        delete wav;
        delete file;
        delete out;
        _setup_codec_speaker(false);
        return;
    }

    while (wav->isRunning()) {
        if (!wav->loop() || (allowKeyAbort && check(AnyKeyPress))) { wav->stop(); }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    // Let the last DMA buffers reach the amplifier: deleting the output stops
    // I2S immediately and throws away whatever was still queued, which is the
    // whole note when the generator finished in a few milliseconds.
    if (drainMs != 0) vTaskDelay(pdMS_TO_TICKS(drainMs));

    delete file;
    delete wav;
    delete out;

    _setup_codec_speaker(false);
}

void playTone(unsigned int frequency, unsigned long duration, short waveType) {
    playToneInternal(
        frequency, duration, waveType, (bruceConfig.soundVolume / AUDIO_VOLUME_MAX) * AUDIO_VOLUME_SCALE, true
    );
}

void playCueSequence(const AudioCueNote *notes, int count, float level, float pitch) {
    if (!bruceConfig.soundEnabled || notes == nullptr || count <= 0 || level <= 0.0f) return;
    if (count > 8) count = 8;

    double total = 0.0;
    int used = 0;
    for (int i = 0; i < count; i++) {
        if (notes[i].freq == 0 || notes[i].ms == 0) break;
        total += (notes[i].ms + notes[i].gap) / 1000.0;
        used++;
    }
    if (used == 0 || total <= 0.0) return;

    // Queue 100 ms of silence after the last note. AudioGeneratorWAV::stop()
    // calls output->stop() the moment it reaches EOF, and AudioOutputI2S::stop()
    // disables + deletes the channel immediately - whatever is still in the DMA
    // ring is discarded. That ring is 3 x 1536 B = 26 ms here, so without a tail
    // every cue lost its last 26 ms (most of a 12 ms NAV_TICK, all of the release
    // of a 50 ms blip), and the 80 ms delay that used to follow the loop could
    // not help because I2S was already off by then. With the tail, EOF only
    // throws away silence.
    // 60 ms, not 100: the ring is 26-52 ms deep (see the buffer count below),
    // so 60 ms still covers the last buffer twice, while a shorter tail keeps a
    // cue from owning the speaker for the next cue's whole window - the reason
    // fast navigation dropped most of the Momentum ticks (each dropped cue is
    // heard as a missing click, i.e. "buggy").
    static const uint32_t CUE_TAIL_MS = 60;
    total += CUE_TAIL_MS / 1000.0;

    // Same DMA preflight as before (3 x 768 B + 1 KB), NOT a larger one: with
    // Wi-Fi up and the driver holding its DMA, `mem` measured a largest free
    // block of 5,364 B on this board, and a cue that refuses to play because it
    // wants 5,632 B is a silent device - the exact failure this pass is fixing.
    // 768 bytes is 192 stereo frames = 8.7 ms per descriptor, 26 ms in total at
    // 22.05 kHz, which is 2x the 13 ms the 44.1 kHz change had left and 2.7x the
    // old 8 kHz's data rate removed as a source of aliasing. The tail below, not
    // the ring, is what guarantees the last samples are heard.
    static const int CUE_DMA_BYTES = 768;
    size_t dmaHave = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    // Three buffers were chosen when the largest free DMA block on the board was
    // 5,364 B, and 3 x 768 is only 26 ms of audio: with Wi-Fi up a delayed 1 ms
    // poll starves the ring and the cue comes out long and choppy. Measured on
    // the phone-era image with 31.7 KB free: ERROR took 403 ms for 360 ms,
    // TRACKER 370 for 314, SUSPECT 509 for 420 - audible gaps in every multi-note
    // cue, which is the "broken" Momentum report. Take the deepest ring the pool
    // allows, and fall back on the old 3 when it does not.
    int dmaBuffers = 3;
    if (dmaHave >= (size_t)6 * CUE_DMA_BYTES + 1024) dmaBuffers = 6;
    else if (dmaHave >= (size_t)5 * CUE_DMA_BYTES + 1024) dmaBuffers = 5;
    else if (dmaHave >= (size_t)4 * CUE_DMA_BYTES + 1024) dmaBuffers = 4;
    const size_t dmaNeed = (size_t)dmaBuffers * CUE_DMA_BYTES + 1024;
    if (dmaHave < dmaNeed) {
        Serial.printf("[AUDIO] cue skipped: DMA block %u < %u bytes\n", (unsigned)dmaHave, (unsigned)dmaNeed);
        return;
    }

    _setup_codec_speaker(true);

    AudioOutputI2S *out = createConfiguredAudioOutput();
    if (!out) {
        _setup_codec_speaker(false);
        return;
    }
    out->SetBuffers(dmaBuffers, CUE_DMA_BYTES);

    // The generator IS the cue: it walks the note table by elapsed time, so a
    // 50 ms note is 50 ms and the next one starts on time. Starting an I2S
    // session per note (the old path) added a teardown silence between notes
    // and forced every note to a 120 ms floor.
    // 22.05 kHz, never the 8 kHz default: at 8 kHz every partial above Nyquist
    // folded down into the band as roughness (the "in a can" report) and the
    // 5 kHz CLASSIC blip was above Nyquist outright. 44.1 kHz fixed that but
    // quartered the ring's real-time depth at the same byte size; 22.05 kHz is
    // above every partial the tables actually keep (10 kHz, see the cutoff in
    // the generator) and leaves 26 ms of buffer.
    AudioFileSourceFunction *file = new AudioFileSourceFunction(total, 1, 22050, 16);
    if (!file) {
        delete out;
        _setup_codec_speaker(false);
        return;
    }

    file->addAudioGenerators([notes, used, level, pitch](const float time) -> float {
        double t = time;
        for (int i = 0; i < used; i++) {
            const double dur = notes[i].ms / 1000.0;
            if (t < dur) {
                const double hz = notes[i].freq * (pitch > 0.0f ? pitch : 1.0f);
                const double phase = TWO_PI * hz * t;
                // A piezo square is the Momentum voice, but a raw sign(sin)
                // aliases on a 44.1 kHz DAC and sounds like static. Keep the
                // odd harmonics that fit under 16 kHz and normalise the sum.
                float v = sinf(phase);
                // Divide by the sum of the partials actually added. The old
                // `v *= 0.75f` did not normalise anything: four partials peak at
                // 1.676, so the low notes (which keep all of them) came out
                // clipped and harsh while the high ones stayed quiet.
                // 10 kHz, not 16 kHz: the source is generated at 22.05 kHz, so
                // a partial above 11 kHz would alias back into the band - a
                // 2.6 kHz note's 5th harmonic would land at 2 kHz as a phantom.
                // Everything kept here is below Nyquist at 22.05 kHz.
                // Softer partials than a pure sawtooth: on the T-Embed's
                // speaker the 5th and 7th at 1/5 and 1/7 are the part that is
                // heard as grit, not pitch (the "broken Momentum" report
                // survived the timing fix, which left the voice as the cause).
                // The 3rd stays (it is what gives the blip an edge); the upper
                // two are halved.
                float norm = 1.0f;
                if (hz * 3.0 <= 10000.0) {
                    v += sinf(3.0 * phase) / 3.5f;
                    norm += 1.0f / 3.5f;
                }
                if (hz * 5.0 <= 10000.0) {
                    v += sinf(5.0 * phase) / 10.0f;
                    norm += 1.0f / 10.0f;
                }
                if (hz * 7.0 <= 10000.0) {
                    v += sinf(7.0 * phase) / 20.0f;
                    norm += 1.0f / 20.0f;
                }
                // No makeup gain. Dividing by the partial sum already puts the
                // worst case (all partials at their peak together) at exactly
                // 1.0; the old x1.15 pushed that into the clamp below, which
                // flattened the top of every loud note into a hard clip - a
                // square-wave buzz that 44.1 kHz now reproduces faithfully.
                v = v / norm;
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                // Attack/release keep the speaker from clicking, but they must
                // scale with the note: a fixed 3 ms + 8 ms envelope eats 11 of
                // a 50 ms Momentum note (a dip between every note, so the chirp
                // sounded chopped and "broken") and all but 1 ms of the 12 ms
                // NAV_TICK, which turned the click into a faint pop. 20 % of
                // the note on each side, capped, leaves the melody intact and
                // still starts and ends every note at zero.
                const double tms = t * 1000.0;
                const double dms = dur * 1000.0;
                const double att = fmin(2.5, dms * 0.2);
                const double rel = fmin(2.5, dms * 0.2);
                if (att > 0.0 && tms < att) v *= (float)(tms / att);
                else if (rel > 0.0 && dms - tms < rel) v *= (float)((dms - tms) / rel);
                return v * level * (notes[i].level / 100.0f) * AUDIO_CUE_SCALE;
            }
            t -= dur;
            const double gap = notes[i].gap / 1000.0;
            if (t < gap) return 0.0f;
            t -= gap;
        }
        return 0.0f;
    });

    AudioGeneratorWAV *wav = new AudioGeneratorWAV();
    if (!wav || !wav->begin(file, out)) {
        Serial.println("[AUDIO] cue begin failed");
        delete wav;
        delete file;
        out->stop(); // uninstall the I2S driver the failed begin may have left
        delete out;
        _setup_codec_speaker(false);
        return;
    }

    const uint32_t startedMs = millis();
    while (wav->isRunning()) {
        if (!wav->loop()) wav->stop();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    // Starvation detector: the generator is fed by this task's 1 ms polling, so
    // if higher-priority WiFi work holds the CPU the cue takes longer than its
    // own length. One line only when that happens - a healthy cue stays silent,
    // and this is the measurement that says whether the DMA ring is deep enough
    // on a board whose largest free DMA block was 5,364 B at the time.
    const uint32_t tookMs = millis() - startedMs;
    if (tookMs > (uint32_t)(total * 1000.0) + 40) {
        Serial.printf(
            "[AUDIO] cue late: %u ms for %u ms (dma block %u)\n",
            (unsigned)tookMs,
            (unsigned)(total * 1000.0),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)
        );
    }

    // No drain delay: the silent tail above was queued after the last note, so
    // the generator's own stop at EOF has already played every audible sample
    // and only throws away silence. Deleting the output alone used to leave the
    // I2S driver installed with this cue's DMA buffers, which is why the first
    // cue after boot sounded right and the rest came out distorted; stop it
    // explicitly in case the generator ran out of samples without stopping.
    out->stop();

    delete wav;
    delete file;
    delete out;
    _setup_codec_speaker(false);
}

#endif

void _tone(unsigned int frequency, unsigned long duration) {
    if (!bruceConfig.soundEnabled) return;

#if defined(BUZZ_PIN)
    tone(BUZZ_PIN, frequency, duration);
#elif defined(HAS_NS4168_SPKR)
#if __has_include(<M5Unified.h>)
    if (frequency == 0) {
        if (duration > 0) delay(duration);
    } else {
        uint8_t m5vol = (bruceConfig.soundVolume * 255) / AUDIO_VOLUME_MAX;
        M5.Speaker.setVolume(m5vol);
        M5.Speaker.tone(frequency, duration);
        if (duration > 0) delay(duration);
    }
#else
    playTone(frequency, duration, 0);
#endif
#endif
}

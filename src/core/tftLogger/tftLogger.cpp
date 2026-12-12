#include <cstddef>
#include <esp32-hal-psram.h>
#include <globals.h>
#include <tftLogger.h>

/*
AUXILIARY FUNCTIONS TO CREATE THE JSONS
*/

/* TFT LOGGER FUNCTIONS */
tft_logger::tft_logger(int16_t w, int16_t h) : BRUCE_TFT_DRIVER(w, h) {}
tft_logger::~tft_logger() {
    clearLog();
    if (log) free(log);
    if (images) free(images);
    log = nullptr;
    images = nullptr;
}

void tft_logger::clearLog() {
    if (log) memset(log, 0, sizeof(tftLog) * MAX_LOG_ENTRIES);
    if (images) memset(images, 0, MAX_LOG_IMAGES * MAX_LOG_IMG_PATH);
    logWriteIndex = 0;
    logStart = 0;
    // A wholesale drop invalidates everything a client holds. The ring restarts
    // its sequence at logStartSeq, so a client that had caught up asks with a
    // sequence the new frame will reach again: it is told "nothing new" while
    // the board repaints, and a client one entry behind is served a frame that
    // starts after the clear. Both leave the mirror with the previous frame's
    // thin border and separator lines missing. Move the sequence past what was
    // dropped and bump the epoch, so the next request is answered in full.
    logStartSeq += logCount;
    ++logEpoch;
    logCount = 0;
    pxPending = false;
}

void tft_logger::addLogEntry(const uint8_t *buffer, uint8_t size) {
    if (!log) return;
    memcpy(log[logWriteIndex].data, buffer, size);
    logWriteIndex = (logWriteIndex + 1) % MAX_LOG_ENTRIES;
    if (logCount < MAX_LOG_ENTRIES)
        ++logCount;
    else {
        // Full: the slot just overwritten was the oldest, so the oldest live
        // sequence moves up with it (see logStartSeq).
        ++logStartSeq;
        logStart = logWriteIndex;
    }
}

void tft_logger::logWriteHeader(uint8_t *buffer, uint8_t &pos, tftFuncs fn) {
    buffer[pos++] = LOG_PACKET_HEADER;
    buffer[pos++] = 0; // placeholder size
    buffer[pos++] = fn;
}

void tft_logger::writeUint16(uint8_t *buffer, uint8_t &pos, uint16_t value) {
    buffer[pos++] = (value >> 8) & 0xFF;
    buffer[pos++] = value & 0xFF;
}

void tft_logger::setLogging(bool _log) {
    clearLog();
    if (_log) {
        size_t logBytes = sizeof(tftLog) * MAX_LOG_ENTRIES;
        size_t imageBytes = MAX_LOG_IMAGES * MAX_LOG_IMG_PATH;
        if (psramFound()) {
            log = static_cast<tftLog *>(ps_malloc(logBytes));
            images = static_cast<char (*)[MAX_LOG_IMG_PATH]>(ps_malloc(imageBytes));
        }
        if (!log) log = static_cast<tftLog *>(malloc(logBytes));
        if (!images) images = static_cast<char (*)[MAX_LOG_IMG_PATH]>(malloc(imageBytes));
        if (!log) log_e("tft_logger: failed to allocate log buffer (%u bytes)", (unsigned)logBytes);
        if (!images) log_e("tft_logger: failed to allocate image buffer (%u bytes)", (unsigned)imageBytes);
        if (!log || !images) {
            if (log) {
                free(log);
                log = nullptr;
            }
            if (images) {
                free(images);
                images = nullptr;
            }
            _log = false;
            log_e("tft_logger: failed to start logging screen data due to insufficient memory");
        }
    } else {
        if (log) free(log);
        if (images) free(images);
        log = nullptr;
        images = nullptr;
    }
    logging = _logging = _log;
    logWriteIndex = 0;
    pxPending = false;
    if (log) memset(log, 0, sizeof(tftLog) * MAX_LOG_ENTRIES);
    logCount = 0;
    // A fresh ring starts empty: every sequence a client holds refers to
    // entries that no longer exist, so the epoch moves and the next request is
    // answered with the whole log instead of an empty delta.
    ++logEpoch;
};
void tft_logger::asyncSerialTaskFunc(void *pv) {
    tft_logger *logger = static_cast<tft_logger *>(pv);
    // This task owns the queue it was started with. A fast stop/start can
    // replace `asyncSerialQueue` while this task is still winding down, so all
    // use of it below goes through `myQueue`, never through the member.
    QueueHandle_t myQueue = logger->asyncSerialQueue;
    tftLog item;
    while (logger->async_serial ||
           (logger->asyncSerialQueue == myQueue && myQueue && uxQueueMessagesWaiting(myQueue) > 0)) {
        if (xQueueReceive(myQueue, &item, pdMS_TO_TICKS(100))) {
            uint8_t *entry = item.data;
            uint8_t fn = entry[2];
            if (fn == DRAWIMAGE) {
                if (!logger->images) {
                    uint8_t size = entry[1];
                    serialDevice->write(entry, size);
                    continue;
                }
                uint8_t imageSlot = entry[12];
                // A half-written entry can carry any slot value; images[] has
                // MAX_LOG_IMAGES rows, so an unchecked slot reads past it.
                if (imageSlot >= MAX_LOG_IMAGES) continue;
                const char *imgPath = logger->images[imageSlot];
                size_t baseLen = 12; // AA SS FN XX XX YY YY Ce Ce Ms Ms FS
                size_t imgLen = strlen(imgPath);
                uint8_t packet[MAX_LOG_SIZE];
                memcpy(packet, entry, baseLen);
                if (imgLen > MAX_LOG_SIZE - baseLen) imgLen = MAX_LOG_SIZE - baseLen;
                memcpy(packet + baseLen, imgPath, imgLen);
                packet[1] = baseLen + imgLen;
                serialDevice->write(packet, baseLen + imgLen);
            } else {
                uint8_t size = entry[1];
                serialDevice->write(entry, size);
            }
        }
    }
    logger->asyncSerialTask = NULL;
    // Only delete the queue if it is still ours. Deleting a replacement that a
    // new startAsyncSerial() just created left the new task with a NULL handle
 // > assert in uxQueueMessagesWaiting (queue.c:2310) and a reboot.
    if (myQueue && logger->asyncSerialQueue == myQueue) {
        logger->asyncSerialQueue = NULL;
        vQueueDelete(myQueue);
    }
    vTaskDelete(NULL);
}

void tft_logger::startAsyncSerial() {
    if (async_serial) return;
    // A previous task may still be draining and tearing down its queue. Wait for
    // it to finish (bounded) before creating a new one, so it cannot delete the
    // new queue out from under the new task.
    for (int i = 0; i < 50 && asyncSerialTask != NULL; i++) vTaskDelay(pdMS_TO_TICKS(10));
    async_serial = true;
    setLogging(true);
    asyncSerialQueue = xQueueCreate(MAX_LOG_ENTRIES, sizeof(tftLog));
    getTftInfo();
    // Can it work with 2048 bytes of heap??
    xTaskCreate(asyncSerialTaskFunc, "async_serial", 4096, this, 1, &asyncSerialTask);
}

void tft_logger::stopAsyncSerial() {
    if (!async_serial) return;
    async_serial = false;
    setLogging(false);
    // Let the task drain and exit itself (it deletes its own queue and clears
    // the handle) before we return, so an immediate start cannot race it.
    for (int i = 0; i < 50 && asyncSerialTask != NULL; i++) vTaskDelay(pdMS_TO_TICKS(10));
}
void tft_logger::getTftInfo() {
    uint8_t buffer[16];
    uint8_t pos = 0;
    logWriteHeader(buffer, pos, SCREEN_INFO);
    writeUint16(buffer, pos, width());
    writeUint16(buffer, pos, height());
    uint8_t rot = 0;
#if defined(HAS_SCREEN)
    rot = getRotation();
#endif
    buffer[pos++] = rot;
    buffer[1] = pos;
    tftLog l;
    memcpy(l.data, buffer, pos);
    pushLogIfUnique(l);
}
void tft_logger::getBinLog(uint8_t *outBuffer, size_t &outSize) {
    getBinLogCore(outBuffer, outSize, false, 0, 0);
}

void tft_logger::getBinLog(uint8_t *outBuffer, size_t &outSize, uint32_t since, uint16_t epoch) {
    getBinLogCore(outBuffer, outSize, true, since, epoch);
}

void tft_logger::getBinLogCore(
    uint8_t *outBuffer, size_t &outSize, bool withState, uint32_t since, uint16_t epoch
) {
    outSize = 0;
    const uint32_t nextSeq = logSeqNow();
    // Can this request be answered as a delta? Only when the client's sequence
    // is still inside what the ring holds: the entries it is missing must all
    // still be here. Anything else (a restarted log, an evicted tail) is
    // answered with the whole log, which replays correctly on a canvas that
    // already has content because a full frame is applied the way it always
    // was.
    bool delta = false;
    int startIdx = 0;
    if (withState && log && epoch == logEpoch && since <= nextSeq && since + 1 >= logStartSeq) {
        delta = true;
        startIdx = (since >= nextSeq) ? logCount : (int)(since + 1 - logStartSeq);
    }

    if (withState) {
        // Ahead of SCREEN_INFO on purpose: the client decides there whether it
        // may resize its canvas, and a resize clears it - which would wipe the
        // frame a delta is only patching.
        uint8_t state[16];
        uint8_t sp = 0;
        logWriteHeader(state, sp, FRAME_STATE);
        writeUint16(state, sp, logEpoch);
        writeUint16(state, sp, (uint16_t)(nextSeq >> 16));
        writeUint16(state, sp, (uint16_t)(nextSeq & 0xFFFF));
        writeUint16(state, sp, delta ? 0 : 1);
        state[1] = sp;
        memcpy(outBuffer + outSize, state, sp);
        outSize += sp;
    }
    // add Screen Info at the beginning of the Bin packet
    uint8_t buffer[16];
    uint8_t pos = 0;
    logWriteHeader(buffer, pos, SCREEN_INFO);
    writeUint16(buffer, pos, width());
    writeUint16(buffer, pos, height());
    uint8_t rot = 0;
#if defined(HAS_SCREEN)
    rot = getRotation();
#endif
    buffer[pos++] = rot;
    buffer[1] = pos;

    memcpy(outBuffer + outSize, buffer, pos);
    outSize += pos;

    if (!log) return;
    // Ring order, not slot order. Once the ring is full, logWriteIndex wraps and
    // the newest entry is written over log[0], so reading log[0..logCount-1]
    // delivered the newest drawing FIRST and the oldest drawings last - a frame
    // painted in the wrong order, with whole regions covered by ops that had
    // been drawn before them. logStart is the oldest live entry.
    for (int i = startIdx; i < logCount; i++) {
        uint8_t *entry = log[(logStart + i) % MAX_LOG_ENTRIES].data;
        if (entry[0] != LOG_PACKET_HEADER) continue;
        uint8_t fn = entry[2];

        if (fn == DRAWIMAGE) {
            if (!images) continue;
            uint8_t imageSlot = entry[12]; // AA SS FN XX XX YY YY Ce Ce Ms Ms FS SLOT
 // 0 1 2 3 4 5 6 7 8 9 10 11 12
            // Bound it: this buffer is read from the web task while the display
            // task writes it, so a half-written entry carries any slot value and
            // images[] has MAX_LOG_IMAGES (1) rows.
            if (imageSlot >= MAX_LOG_IMAGES) continue;
            const char *imgPath = images[imageSlot];
            size_t baseLen = 12; // AA SS FN XX XX YY YY Ce Ce Ms Ms FS + PATH
            size_t imgLen = strlen(imgPath);
            if (outSize + baseLen + imgLen > MAX_LOG_SIZE * MAX_LOG_ENTRIES) continue;

            memcpy(outBuffer + outSize, entry, baseLen);
            outSize += baseLen;
            memcpy(outBuffer + outSize, imgPath, imgLen);
            outSize += imgLen;

            outBuffer[outSize - imgLen - baseLen + 1] = baseLen + imgLen; // update packet size
        } else {
            uint8_t size = entry[1];
            if (size > MAX_LOG_SIZE) continue; // entry still being written
            if (outSize + size > MAX_LOG_SIZE * MAX_LOG_ENTRIES) continue;
            memcpy(outBuffer + outSize, entry, size);
            outSize += size;
        }
    }
}

void tft_logger::restoreLogger() {
    if (_logging) logging = true;
}

bool tft_logger::isLogEqual(const tftLog &a, const tftLog &b) {
    uint8_t sizeA = a.data[1];
    uint8_t sizeB = b.data[1];
    if (sizeA != sizeB) return false;
    return memcmp(a.data, b.data, sizeA) == 0;
}

void tft_logger::pushLogIfUnique(const tftLog &l) {
    if (!log) return;
    for (int i = 0; i < logCount; i++) {
        if (isLogEqual(log[(logStart + i) % MAX_LOG_ENTRIES], l)) {
            return; // Entry already exists
        }
    }
    // Full ring: the slot about to be overwritten IS the oldest entry, so the
    // start moves with the write cursor and getBinLog keeps emitting in order.
    // The sequence of the oldest live entry moves with it, which keeps the
    // "position == sequence" mapping the delta protocol relies on.
    if (logCount == MAX_LOG_ENTRIES) {
        logStart = (logStart + 1) % MAX_LOG_ENTRIES;
        ++logStartSeq;
    } else
        ++logCount;
    memcpy(log[logWriteIndex].data, l.data, l.data[1]);
    logWriteIndex = (logWriteIndex + 1) % MAX_LOG_ENTRIES;
    if (async_serial && asyncSerialQueue) { xQueueSend(asyncSerialQueue, &l, 0); }
}

bool tft_logger::removeLogEntriesInsideRect(int rx, int ry, int rw, int rh) {
    bool r = false;
    int rx1 = rx;
    int ry1 = ry;
    int rx2 = rx + rw;
    int ry2 = ry + rh;

    if (!log) return false;
    for (int i = 0; i < logCount; i++) {
        uint8_t *data = log[i].data;
        if (data[0] != LOG_PACKET_HEADER) continue;
        int px = (data[3] << 8) | data[4];
        int py = (data[5] << 8) | data[6];
        if (px >= rx1 && px < rx2 && py >= ry1 && py < ry2) {
            data[0] = 0; // Mark as deleted
            r = true;
        }
    }
    return r;
}

void tft_logger::removeOverlappedImages(int x, int y, int center, int ms) {
    if (!log) return;
    for (int i = 0; i < logCount; i++) {
        uint8_t *data = log[i].data;
        if (data[0] != LOG_PACKET_HEADER) continue;
        uint8_t fn = data[2];
        if (fn != DRAWIMAGE) continue;
        int px = (data[3] << 8) | data[4];
        int py = (data[5] << 8) | data[6];
        int pcenter = (data[7] << 8) | data[8];
        int pms = (data[9] << 8) | data[10];
        if (px == x && py == y && pcenter == center && pms == ms) {
            data[0] = 0; // Mark as deleted
        }
    }
}

// Emit the pending run of drawPixel() calls as one line entry. Runs are what
// make pixel-by-pixel drawing (borders, graphs) visible in the navigator
// without spending one log slot per pixel.
void tft_logger::flushPixelRun() {
    if (!pxPending) return;
    pxPending = false;
    int16_t span = 1;
    if (pxOrient == 1) span = (pxEnd >= pxX ? pxEnd - pxX : pxX - pxEnd) + 1;
    if (pxOrient == 2) span = (pxEnd >= pxY ? pxEnd - pxY : pxY - pxEnd) + 1;

    uint8_t buffer[MAX_LOG_SIZE];
    uint8_t pos = 0;
    if (pxOrient == 2) {
        logWriteHeader(buffer, pos, DRAWFASTVLINE);
        writeUint16(buffer, pos, pxX);
        writeUint16(buffer, pos, pxEnd < pxY ? pxEnd : pxY);
        writeUint16(buffer, pos, span);
    } else {
        logWriteHeader(buffer, pos, DRAWFASTHLINE);
        writeUint16(buffer, pos, pxEnd < pxX ? pxEnd : pxX);
        writeUint16(buffer, pos, pxY);
        writeUint16(buffer, pos, span);
    }
    writeUint16(buffer, pos, pxColor);
    buffer[1] = pos;

    tftLog l;
    memcpy(l.data, buffer, pos);
    pushLogIfUnique(l);
}

void tft_logger::drawPixel(int32_t x, int32_t y, uint32_t color) {
    if (logging && log) {
        uint16_t c = (uint16_t)color;
        bool extends = false;
        if (pxPending && pxColor == c) {
            if (pxOrient == 0) {
                if (y == pxY && (x == pxX + 1 || x == pxX - 1)) {
                    pxOrient = 1;
                    pxEnd = (int16_t)x;
                    extends = true;
                } else if (x == pxX && (y == pxY + 1 || y == pxY - 1)) {
                    pxOrient = 2;
                    pxEnd = (int16_t)y;
                    extends = true;
                }
            } else if (pxOrient == 1) {
                int16_t dir = (pxEnd >= pxX) ? 1 : -1;
                if (y == pxY && x == pxEnd + dir) {
                    pxEnd = (int16_t)x;
                    extends = true;
                }
            } else {
                int16_t dir = (pxEnd >= pxY) ? 1 : -1;
                if (x == pxX && y == pxEnd + dir) {
                    pxEnd = (int16_t)y;
                    extends = true;
                }
            }
        }
        if (extends) {
            // Cap a run so a whole-screen line cannot sit unflushed.
            int16_t span = pxOrient == 1 ? (pxEnd >= pxX ? pxEnd - pxX : pxX - pxEnd)
                                         : (pxEnd >= pxY ? pxEnd - pxY : pxY - pxEnd);
            if (span >= 63) flushPixelRun();
        } else {
            flushPixelRun();
            pxPending = true;
            pxOrient = 0;
            pxX = (int16_t)x;
            pxY = (int16_t)y;
            pxEnd = (int16_t)x;
            pxColor = c;
        }
    }
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawPixel(x, y, color);
}

void tft_logger::fillScreen(int32_t color) {
    if (logging) {
        clearLog();
        checkAndLog(FILLSCREEN, color);
    }
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillScreen(color);
}

void tft_logger::imageToBin(uint8_t fs, String file, int x, int y, bool center, int Ms) {
    if (!logging) return;
    if (!log || !images) return;
    flushPixelRun();

    removeOverlappedImages(x, y, center, Ms);

    // Try to find or store in images[MAX_LOG_IMAGES][MAX_LOG_IMG_PATH];
    uint8_t imageSlot = 0xFF;
    for (int i = 0; i < MAX_LOG_IMAGES; ++i) {
        if (strcmp(images[i], file.c_str()) == 0) {
            imageSlot = i;
            break;
        }
    }
    if (imageSlot == 0xFF) {
        for (int i = 0; i < MAX_LOG_IMAGES; ++i) {
            if (images[i][0] == 0) {
                strncpy(images[i], file.c_str(), sizeof(images[i]) - 1);
                images[i][sizeof(images[i]) - 1] = 0;
                imageSlot = i;
                break;
            }
        }
    }

    // Use image path as identifier in log.data
    uint8_t buffer[MAX_LOG_SIZE];
    uint8_t pos = 0;
    logWriteHeader(buffer, pos, DRAWIMAGE);

    writeUint16(buffer, pos, x);
    writeUint16(buffer, pos, y);
    writeUint16(buffer, pos, center);
    writeUint16(buffer, pos, Ms);
    buffer[pos++] = fs; // 0=SD and 2=LittleFS
    buffer[pos++] = imageSlot;

    // Store the file path string in the remainder of the buffer
    size_t fileLen = strlen(images[imageSlot]);
    size_t maxLen = MAX_LOG_SIZE - pos;
    if (fileLen > maxLen) fileLen = maxLen;
    memcpy(buffer + pos, images[imageSlot], fileLen);
    pos += fileLen;

    buffer[1] = pos; // update size

    tftLog l;
    memcpy(l.data, buffer, pos);
    pushLogIfUnique(l);

    restoreLogger();
}

void tft_logger::drawLine(int32_t x, int32_t y, int32_t x1, int32_t y1, int32_t color) {
    if (logging) checkAndLog(DRAWLINE, x, y, x1, y1, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawLine(x, y, x1, y1, color);
    restoreLogger();
}

void tft_logger::drawRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t color) {
    if (logging) checkAndLog(DRAWRECT, x, y, w, h, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawRect(x, y, w, h, color);
    restoreLogger();
}

void tft_logger::fillRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t color) {
    if (logging) {
        if (w > 4 && h > 4) removeLogEntriesInsideRect(x, y, w, h);
        checkAndLog(FILLRECT, x, y, w, h, color);
    }
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillRect(x, y, w, h, color);
    restoreLogger();
}

void tft_logger::drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, int32_t color) {
    if (logging) checkAndLog(DRAWROUNDRECT, x, y, w, h, r, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawRoundRect(x, y, w, h, r, color);
    restoreLogger();
}

void tft_logger::fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, int32_t color) {
    if (logging) {
        removeLogEntriesInsideRect(x, y, w, h);
        checkAndLog(FILLROUNDRECT, x, y, w, h, r, color);
    }
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillRoundRect(x, y, w, h, r, color);
    restoreLogger();
}

void tft_logger::drawCircle(int32_t x, int32_t y, int32_t r, int32_t color) {
    if (logging) checkAndLog(DRAWCIRCLE, x, y, r, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawCircle(x, y, r, color);
    restoreLogger();
}

void tft_logger::fillCircle(int32_t x, int32_t y, int32_t r, int32_t color) {
    if (logging) checkAndLog(FILLCIRCLE, x, y, r, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillCircle(x, y, r, color);
    restoreLogger();
}

void tft_logger::drawEllipse(int16_t x, int16_t y, int32_t rx, int32_t ry, uint16_t color) {
    if (logging) checkAndLog(DRAWELIPSE, x, y, rx, ry, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawEllipse(x, y, rx, ry, color);
    restoreLogger();
}

void tft_logger::fillEllipse(int16_t x, int16_t y, int32_t rx, int32_t ry, uint16_t color) {
    if (logging) checkAndLog(FILLELIPSE, x, y, rx, ry, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillEllipse(x, y, rx, ry, color);
    restoreLogger();
}

void tft_logger::drawTriangle(
    int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, int32_t color
) {
    if (logging) checkAndLog(DRAWTRIAGLE, x1, y1, x2, y2, x3, y3, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawTriangle(x1, y1, x2, y2, x3, y3, color);
    restoreLogger();
}

void tft_logger::fillTriangle(
    int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, int32_t color
) {
    if (logging) checkAndLog(FILLTRIANGLE, x1, y1, x2, y2, x3, y3, color);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::fillTriangle(x1, y1, x2, y2, x3, y3, color);
    restoreLogger();
}
void tft_logger::drawArc(
    int32_t x, int32_t y, int32_t r, int32_t ir, uint32_t startAngle, uint32_t endAngle, uint32_t fg_color,
    uint32_t bg_color, bool smoothArc
) {
    if (logging)
        checkAndLog(
            DRAWARC, x, y, r, ir, (int32_t)startAngle, (int32_t)endAngle, (int32_t)fg_color, (int32_t)bg_color
        );
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawArc(x, y, r, ir, startAngle, endAngle, fg_color, bg_color, smoothArc);
    restoreLogger();
}

void tft_logger::drawWideLine(float ax, float ay, float bx, float by, float wd, int32_t fg, int32_t bg) {
    if (logging)
        checkAndLog(
            DRAWWIDELINE, (uint16_t)ax, (uint16_t)ay, (uint16_t)bx, (uint16_t)by, (uint16_t)wd, fg, bg
        );
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawWideLine(ax, ay, bx, by, wd, fg, bg);
    restoreLogger();
}

void tft_logger::drawFastVLine(int32_t x, int32_t y, int32_t h, int32_t fg) {
    if (logging) checkAndLog(DRAWFASTVLINE, x, y, h, fg);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawFastVLine(x, y, h, fg);
    restoreLogger();
}

void tft_logger::drawFastHLine(int32_t x, int32_t y, int32_t w, int32_t fg) {
    if (logging) checkAndLog(DRAWFASTHLINE, x, y, w, fg);
    if (isSleeping) return;
    BRUCE_TFT_DRIVER::drawFastHLine(x, y, w, fg);
    restoreLogger();
}

void tft_logger::log_drawString(String s, tftFuncs fn, int32_t x, int32_t y) {
    if (!logging) return;
    if (!log) return;
    flushPixelRun();
    if (removeLogEntriesInsideRect(x, y, s.length() * LW * currentTextSize(), s.length() * LH * currentTextSize())) {
        // debug purpose
        // Serial.printf("Something was removed while processing: %s\n", s.c_str());
    }

    uint8_t buffer[MAX_LOG_SIZE];
    uint8_t pos = 0;
    logWriteHeader(buffer, pos, fn);

    writeUint16(buffer, pos, x);
    writeUint16(buffer, pos, y);
    writeUint16(buffer, pos, currentTextSize());
    writeUint16(buffer, pos, currentTextColor());
    writeUint16(buffer, pos, currentTextBgColor());

    size_t maxLen = MAX_LOG_SIZE - pos - 1;
    size_t len = s.length();
    if (len > maxLen) len = maxLen;
    memcpy(buffer + pos, s.c_str(), len);
    pos += len;

    buffer[1] = pos;

    tftLog l;
    memcpy(l.data, buffer, pos);
    pushLogIfUnique(l);
    logging = false;
}

int16_t tft_logger::drawString(const String &string, int32_t x, int32_t y, uint8_t font) {
    log_drawString(string, DRAWSTRING, x, y);
    int16_t r;
    if (isSleeping) return string.length();
    r = BRUCE_TFT_DRIVER::drawString(string, x, y, font);
    restoreLogger();
    return r;
}

int16_t tft_logger::drawCentreString(const String &string, int32_t x, int32_t y, uint8_t font) {
    log_drawString(string, DRAWCENTRESTRING, x, y);
    int16_t r;
    if (isSleeping) return string.length();
    r = BRUCE_TFT_DRIVER::drawCentreString(string, x, y, font);
    restoreLogger();
    return r;
}

int16_t tft_logger::drawRightString(const String &string, int32_t x, int32_t y, uint8_t font) {
    log_drawString(string, DRAWRIGHTSTRING, x, y);
    int16_t r;
    if (isSleeping) return string.length();
    r = BRUCE_TFT_DRIVER::drawRightString(string, x, y, font);
    restoreLogger();
    return r;
}

void tft_logger::log_print(String s) {
    if (!logging) return;
    if (!log) return;
    flushPixelRun();

    // Deliberately NOT pruning the entries this text is about to cover.
    // removeLogEntriesInsideRect() deletes a log entry when its ANCHOR falls in
    // the rectangle - but FILLSCREEN has no x/y at all (its two payload bytes
    // are the colour), and any entry that legitimately shares its corner with
    // the new text is deleted too. A header refresh that prints at (0,0) with a
    // padded string therefore wiped the whole screen out of the log: the mirror
    // kept the border and the clock and lost everything else, which is exactly
    // the "after a few clicks parts of the GUI are missing, navigation still
    // works" report. Replaying every op in order is also what the panel itself
    // does: a later draw covers an earlier one, no deletion needed.
    uint8_t buffer[MAX_LOG_SIZE];
    uint8_t pos = 0;
    logWriteHeader(buffer, pos, PRINT);

    writeUint16(buffer, pos, getCursorX());
    writeUint16(buffer, pos, getCursorY());
    writeUint16(buffer, pos, currentTextSize());
    writeUint16(buffer, pos, currentTextColor());
    writeUint16(buffer, pos, currentTextBgColor());

    size_t maxLen = MAX_LOG_SIZE - pos - 1;
    size_t len = s.length();
    if (len > maxLen) len = maxLen;
    memcpy(buffer + pos, s.c_str(), len);
    pos += len;

    buffer[1] = pos;

    tftLog l;
    memcpy(l.data, buffer, pos);
    pushLogIfUnique(l);
}

size_t tft_logger::print(const String &s) {
    size_t totalPrinted = 0;
    int remaining = s.length();
    int offset = 0;

    const int maxChunkSize = MAX_LOG_SIZE - 13; // 13 bytes reserved to header + metadata

    while (remaining > 0) {
        int chunkSize = (remaining > maxChunkSize) ? maxChunkSize : remaining;
        String chunk = s.substring(offset, offset + chunkSize);

        log_print(chunk);
        if (isSleeping) totalPrinted += chunk.length();
        else totalPrinted += BRUCE_TFT_DRIVER::print(chunk);

        offset += chunkSize;
        remaining -= chunkSize;
    }

    return totalPrinted;
}

size_t tft_logger::println(void) { return print("\n"); }

size_t tft_logger::println(const String &s) { return print(s + "\n"); }

size_t tft_logger::println(char c) { return print(String(c) + "\n"); }

size_t tft_logger::println(unsigned char b, int base) { return print(String(b, base) + "\n"); }

size_t tft_logger::println(int n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(unsigned int n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(long n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(unsigned long n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(long long n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(unsigned long long n, int base) { return print(String(n, base) + "\n"); }

size_t tft_logger::println(double n, int digits) { return print(String(n, digits) + "\n"); }

size_t tft_logger::print(char c) { return print(String(c)); }

size_t tft_logger::print(unsigned char b, int base) { return print(String(b, base)); }

size_t tft_logger::print(int n, int base) { return print(String(n, base)); }

size_t tft_logger::print(unsigned int n, int base) { return print(String(n, base)); }

size_t tft_logger::print(long n, int base) { return print(String(n, base)); }

size_t tft_logger::print(unsigned long n, int base) { return print(String(n, base)); }

size_t tft_logger::print(long long n, int base) { return print(String(n, base)); }

size_t tft_logger::print(unsigned long long n, int base) { return print(String(n, base)); }

size_t tft_logger::print(double n, int digits) { return print(String(n, digits)); }

size_t tft_logger::printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    char buf[256];
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return print(String(buf));
}

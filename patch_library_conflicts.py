import os
import re
import glob

print("Patching library conflicts with ESP32 core...")

# List of conflicts: (file_pattern, search_pattern, replace_pattern)
conflicts = [
    (
        ".pio/libdeps/*/ESP8266SAM/src/render.c",
        r'static void yield\(\)',
        'static void sam_yield()'
    ),
    (
        ".pio/libdeps/*/ESP8266SAM/src/render.c",
        r'\byield\(\);',
        'sam_yield();'
    ),
    (
        ".pio/libdeps/*/JPEGDecoder/src/picojpeg.c",
        r'static uint8 init\(void\)',
        'static uint8 picojpeg_init(void)'
    ),
    (
        ".pio/libdeps/*/JPEGDecoder/src/picojpeg.c",
        r'\binit\(\);',
        'picojpeg_init();'
    ),
    (
        ".pio/libdeps/*/ESP Amiibolink/src/amiibolink.h",
        r'#include <NimBLEDevice.h>',
        '#include <Arduino.h>\n#include <NimBLEDevice.h>'
    ),
    (
        ".pio/libdeps/*/ESP Chameleon Ultra/src/chameleonUltra.h",
        r'#include <NimBLEDevice.h>',
        '#include <Arduino.h>\n#include <NimBLEDevice.h>'
    ),
    (
        ".pio/libdeps/*/ESP PN32BLE/src/pn532_ble.h",
        r'#include <NimBLEDevice.h>',
        '#include <Arduino.h>\n#include <NimBLEDevice.h>'
    ),
    # ST25R3916-fork: support IRQ-less operation (I2C units have no interrupt
    # line). When int_pin < 0 we skip attaching the GPIO interrupt and poll the
    # chip's IRQ register over the bus instead of gating on digitalRead(int_pin).
    # The fork is pinned to a fixed commit in platformio.ini so these patterns
    # stay valid.
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.cpp",
        r'(?s)pinMode\(int_pin, INPUT\);.*?attachInterrupt\(int_pin, irq_handler, RISING\);',
        'if (int_pin >= 0) {\n'
        '    pinMode(int_pin, INPUT);\n'
        '    Callback<void()>::func = std::bind(&RfalRfST25R3916Class::setISRPending, this);\n'
        '    irq_handler = static_cast<ST25R3916IrqHandler>(Callback<void()>::callback);\n'
        '    attachInterrupt(int_pin, irq_handler, RISING);\n'
        '  }'
    ),
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.cpp",
        r'detachInterrupt\(int_pin\);',
        'if (int_pin >= 0) { detachInterrupt(int_pin); }'
    ),
    # Without an IRQ pin, isISRPending() must return true unconditionally: rfalWorker()
    # (rfal_rfst25r3916.cpp) polls it once per tick to decide whether to read the chip's IRQ
    # status registers at all, and that's the *only* thing that drives card-detection polling
    # in I2C mode. Returning the real isr_pending flag instead (which nothing ever sets without
    # a GPIO ISR) makes rfalWorker() never check the chip, so no tag is ever detected.
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.cpp",
        r'return \(isr_pending \|\| \(digitalRead\(int_pin\) == HIGH\)\);',
        'return (int_pin < 0) ? true : (isr_pending || (digitalRead(int_pin) == HIGH));'
    ),
    # isISRPending() being unconditionally true in I2C mode (needed above) means every one of
    # the 11 post-transaction "if (isISRPending()) { ...; st25r3916Isr(); }" checks in
    # st25r3916_com.cpp also fires on every single register access, and st25r3916Isr() ->
    # st25r3916CheckForReceivedInterrupts() -> another register read -> checks isISRPending()
    # again -> recurses forever, blowing the stack (stack-canary panic right after
    # "[ST25R] begin: mode=I2C"). Guard st25r3916Isr() against re-entrancy instead of touching
    # isISRPending(), so the legitimate per-tick poll from rfalWorker() keeps working. The guard
    # only applies when int_pin < 0: in real IRQ/SPI mode a nested call means a genuine new
    # interrupt arrived mid-transaction (isr_pending was already cleared by the com.cpp caller
    # right before it), and skipping that call would drop/delay a real event, so SPI keeps the
    # library's original (unbounded but legitimate) recursive behavior untouched.
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.h",
        r'volatile bool bus_busy;',
        'volatile bool bus_busy;\n    volatile bool isr_active;'
    ),
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.cpp",
        r'bus_busy = false;',
        'bus_busy = false;\n  isr_active = false;'
    ),
    (
        ".pio/libdeps/*/ST25R3916-fork/src/st25r3916_interrupt.cpp",
        r'void RfalRfST25R3916Class::st25r3916Isr\(void\)\n'
        r'\{\n'
        r'  if \(!isBusBusy\(\)\) \{\n'
        r'    st25r3916CheckForReceivedInterrupts\(\);\n'
        r'\n'
        r'    // Check if callback is set and run it\n'
        r'    if \(NULL != st25r3916interrupt\.callback\) \{\n'
        r'      st25r3916interrupt\.callback\(\);\n'
        r'    \}\n'
        r'  \} else \{\n'
        r'    setISRPending\(\);\n'
        r'  \}\n'
        r'\}\n',
        'void RfalRfST25R3916Class::st25r3916Isr(void)\n'
        '{\n'
        '  if (isr_active && int_pin < 0) { return; }\n'
        '  isr_active = true;\n'
        '  if (!isBusBusy()) {\n'
        '    st25r3916CheckForReceivedInterrupts();\n'
        '\n'
        '    // Check if callback is set and run it\n'
        '    if (NULL != st25r3916interrupt.callback) {\n'
        '      st25r3916interrupt.callback();\n'
        '    }\n'
        '  } else {\n'
        '    setISRPending();\n'
        '  }\n'
        '  isr_active = false;\n'
        '}\n'
    ),
    # In polling mode read the IRQ registers exactly once per call (the read
    # auto-clears them on the chip); in IRQ mode keep draining while the pin is
    # high. Converts the edge-drain while-loop into a do/while.
    (
        ".pio/libdeps/*/ST25R3916-fork/src/st25r3916_interrupt.cpp",
        r'(?s)while \(digitalRead\(int_pin\) == HIGH\) \{.*?iregs\[3\] << 24;\s*\}',
        'do {\n'
        '    st25r3916ReadMultipleRegisters(ST25R3916_REG_IRQ_MAIN, iregs, ST25R3916_INT_REGS_LEN);\n'
        '\n'
        '    irqStatus |= (uint32_t)iregs[0];\n'
        '    irqStatus |= (uint32_t)iregs[1] << 8;\n'
        '    irqStatus |= (uint32_t)iregs[2] << 16;\n'
        '    irqStatus |= (uint32_t)iregs[3] << 24;\n'
        '  } while (int_pin >= 0 && digitalRead(int_pin) == HIGH);'
    ),
    # The I2C constructor's member-init list never sets cs_pin, so it's left
    # as whatever garbage was on the heap. rfalInitialize() then unconditionally
    # does pinMode(cs_pin, OUTPUT)/digitalWrite(cs_pin, HIGH), which panics with
    # "Invalid IO <garbage>" on I2C-only boards that have no CS line wired.
    # Skip the CS pin setup entirely when running in I2C mode.
    (
        ".pio/libdeps/*/ST25R3916-fork/src/rfal_rfst25r3916.cpp",
        r'pinMode\(cs_pin, OUTPUT\);\s*\n\s*digitalWrite\(cs_pin, HIGH\);',
        'if (!i2c_enabled) {\n'
        '    pinMode(cs_pin, OUTPUT);\n'
        '    digitalWrite(cs_pin, HIGH);\n'
        '  }'
    ),
    # NFC-A anti-collision (SENS/SDD/SEL) response timeout is ~120us -
    # generous enough for a real tag's silicon, but too tight for a
    # PN532-in-target-mode emulator, which relays TgInitAsTarget/AutoColl over
    # I2C to its host. Bench-confirmed: with this at spec (1620/fc), the
    # ST25R3916 reader never once completed activation against a PN532 T4T
    # target across the whole test session; bumped to 5ms, it did (still not
    # every attempt - see the retry patch right below for the other half of
    # this fix - but previously it was zero times ever).
    (
        ".pio/libdeps/*/NFC-RFAL-fork/src/rfal_nfca.h",
        r'#define RFAL_NFCA_FDTMIN          1620U',
        '#define RFAL_NFCA_FDTMIN          rfalConvMsTo1fc(5)'
    ),
    # SDD_REQ/SEL_REQ retries during anti-collision are unconditionally
    # disabled (rt=0, meaning a single-shot attempt) whenever devLimit != 0 -
    # i.e. exactly Bruce's own single-target read/emulate-read case
    # (params.devLimit = 1 in ST25R3916.cpp). One missed/late response (see
    # the FDTMIN patch above) then fails activation outright with no recourse.
    # Retries cost only a few ms of delay and are otherwise unconditionally
    # safe, so always allow them instead of gating on devLimit.
    (
        ".pio/libdeps/*/NFC-RFAL-fork/src/rfal_nfca.cpp",
        r'\(devLimit == 0U\) \? RFAL_NFCA_N_RETRANS : 0U',
        '/* Bruce: always retry, see patch_library_conflicts.py */ RFAL_NFCA_N_RETRANS'
    ),
    # The WUPA sent at the top of rfalNfcaPollerFullCollisionResolution() (the anti-collision
    # pass POLL_COLAVOIDANCE actually runs, heavier than the lightweight TECHDETECT probe) had no
    # retry wrapper at all - unlike the SDD_REQ/SEL_REQ calls below it, a single missed/late
    # response against a PN532 I2C-relayed target fails the whole collision resolution outright
    # (ST_ERR_TIMEOUT) with zero recourse. Bench-confirmed this was the dominant remaining cause
    # of ST25R3916 failing to activate a PN532 T4T target: once this call times out, devCnt stays
    # 0 for NFC-A and the multi-tech discovery (A|B|V|F) falls through to NFC-F, which a PN532
    # armed for T4T still answers (FeliCaParams/POL_REQ listening can't be disabled independently
    # of Mode - see PN532.cpp), producing a wrong-protocol device that fails Activation instead of
    # surfacing the real NFC-A timeout. Wrapping this call the same way as SDD/SEL fixed it.
    (
        ".pio/libdeps/*/NFC-RFAL-fork/src/rfal_nfca.cpp",
        r'ret = rfalRfDev->rfalISO14443ATransceiveShortFrame\(RFAL_14443A_SHORTFRAME_CMD_WUPA, \(uint8_t \*\)&nfcaDevList->sensRes, \(uint8_t\)rfalConvBytesToBits\(sizeof\(rfalNfcaSensRes\)\), &rcvLen, RFAL_NFCA_FDTMIN\);',
        'rfalNfcaTxRetry(ret, rfalRfDev->rfalISO14443ATransceiveShortFrame(RFAL_14443A_SHORTFRAME_CMD_WUPA, (uint8_t *)&nfcaDevList->sensRes, (uint8_t)rfalConvBytesToBits(sizeof(rfalNfcaSensRes)), &rcvLen, RFAL_NFCA_FDTMIN), (/* Bruce: WUPA had no retry at all - see patch_library_conflicts.py */ RFAL_NFCA_N_RETRANS), RFAL_NFCA_T_RETRANS);'
    ),
    # 2 retries (EMVCo default) is occasionally still not enough margin for PN532's I2C-relayed
    # response time under load; bumped to 4 as a balance between activation reliability and not
    # inflating worst-case discovery latency against genuinely absent tags.
    (
        ".pio/libdeps/*/NFC-RFAL-fork/src/rfal_nfca.cpp",
        r'#define RFAL_NFCA_N_RETRANS         2U',
        '#define RFAL_NFCA_N_RETRANS         4U'
    ),
    # --- ESPAsyncWebServer: never park a response on a refused write ----------
    # Measured on this board (`webui -noAp`, repeated /index.js, row 264): after
    # 3-4 whole 8,600 B fetches the response stops mid-body and every later
    # request answers 000 until a reboot.  Serial trace at the stall shows
    # `wsb len=0 st=1 sent=0 clen=8600 win=5744` - a fresh response whose first
    # client->add() returned 0 while the socket still had 5,744 B of send space.
    # That is lwIP ERR_MEM (internal heap exhausted), not back-pressure: no ACK
    # will ever arrive to retry it, and with only ~17-22 KB internal heap the
    # parked request+pcb+buffers (~5 KB each) exhaust the rest, so every later
    # accept and tcp_write fails too.  Close that one connection instead: the
    # resources are freed immediately and the browser retries on a fresh one.
    # A 10 s no-progress watchdog covers the other park (the in-flight credit
    # gate) where nothing is written at all.
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponseImpl.h",
        r'  // intermediate buffer to copy outbound data to, also it will keep pending data between _send calls',
        '  // intermediate buffer to copy outbound data to, also it will keep pending data between _send calls\n'
        '  // Vandeta: last time a byte was handed to the socket; write_send_buffs()\n'
        '  // uses it to drop a response the transport stopped draining.\n'
        '  uint32_t _lastProgress{0};'
    ),
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'  _ackedLength \+= len;\n\n  size_t payloadlen\{0\};  // amount of data to be written to tcp sockbuff during this call, used as return value of this method\n\n  // send http headers first',
        '  // Vandeta: a response that has had nothing handed to the socket for 10 s\n'
        '  // is wedged (address-space credit gate or a refused write); close it so the\n'
        '  // request, pcb and buffers are freed instead of leaking until a reboot.\n'
        '  const uint32_t progressNow = millis();\n'
        '  if (_lastProgress == 0) _lastProgress = progressNow;\n'
        '  if (_state > RESPONSE_SETUP && _state < RESPONSE_END &&\n'
        '      (progressNow - _lastProgress) > 10000) {\n'
        '    _state = RESPONSE_FAILED;\n'
        '    request->client()->close();\n'
        '    return 0;\n'
        '  }\n\n'
        '  _ackedLength += len;\n\n'
        '  size_t payloadlen{0};  // amount of data to be written to tcp sockbuff during this call, used as return value of this method\n\n'
        '  // send http headers first'
    ),
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'    if \(_writtenHeadersLength < _assembled_headers\.length\(\)\) \{',
        '    if (pcb_written == 0 && request->client()->space() > 0) {\n'
        '      // Vandeta: room available but nothing accepted = lwIP ERR_MEM.\n'
        '      _state = RESPONSE_FAILED;\n'
        '      request->client()->close();\n'
        '      return 0;\n'
        '    }\n'
        '    if (_writtenHeadersLength < _assembled_headers.length()) {'
    ),
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'        if \(added_len != _send_buffer_len - _send_buffer_offset\) \{',
        '        if (added_len == 0 && request->client()->space() > 0) {\n'
        '          // Vandeta: see the header path - ERR_MEM with room is a dead\n'
        '          // connection, not back-pressure.\n'
        '          _state = RESPONSE_FAILED;\n'
        '          request->client()->close();\n'
        '          return payloadlen;\n'
        '        }\n'
        '        if (added_len != _send_buffer_len - _send_buffer_offset) {'
    ),
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'    // execute sending whatever we have in sock buffs now\n    request->client\(\)->send\(\);\n    _writtenLength \+= payloadlen;',
        '    // execute sending whatever we have in sock buffs now\n'
        '    request->client()->send();\n'
        '    _writtenLength += payloadlen;\n'
        '    if (payloadlen) _lastProgress = millis();'
    ),
    # --- AsyncTCP: keep one segment in flight (row 305) --------------------
    # Rows 270-272 measured the stall exactly: the first client->add() of an
    # 8,600 B response returns 0 while the socket still has 5,744 B of send
    # space, tcp_output answers ERR_MEM, and the pcb holds `unsent=4/5858B` with
    # `unacked=0` - five 1,528 B pbufs still live 40 s later, taken out of the
    # same internal DMA-capable heap the Wi-Fi driver needs for its four static
    # TX buffers.  Row 304 capped add() to one MSS; that bought nothing because
    # the loop in write_send_buffs() calls add() again while space() is still
    # large, so the whole 5,744 B window landed in one pass and all six pbufs
    # were parked before tcp_output ran.  Gate the window itself: report no
    # space while a segment is queued, so exactly one 2xMSS stage goes to lwIP
    # at a time and the driver always has a TX buffer free.  ACKs (and the poll
    # path) re-enter write_send_buffs(), so the body continues one stage per
    # round trip instead of parking the queue behind a refused write.
    (
        ".pio/libdeps/*/AsyncTCP/src/AsyncTCP.cpp",
        r'size_t AsyncClient::space\(\) const \{\n  if \(\(_pcb != NULL\) && \(_pcb->state == ESTABLISHED\)\) \{\n    return tcp_sndbuf\(_pcb\);\n  \}\n  return 0;\n\}',
        'size_t AsyncClient::space() const {\n'
        '  if ((_pcb != NULL) && (_pcb->state == ESTABLISHED)) {\n'
        '    // Vandeta: advertise room only when nothing is queued (see patch file).\n'
        '    if (tcp_sndqueuelen(_pcb) > 0) {\n'
        '      return 0;\n'
        '    }\n'
        '    return tcp_sndbuf(_pcb);\n'
        '  }\n'
        '  return 0;\n'
        '}'
    ),
    # The 2xMSS staging buffer is the big per-response allocation.  On the
    # T-Embed the WebUI starts with ~22 KB internal free and every 8,600 B asset
    # allocates/frees 2.8 KB there; measured after the mDNS fix, two responses
    # complete and the third takes the station link down (ping 0/2).  This board
    # has 8 MB of PSRAM that the transfer path already uses for its big buffers,
    # so stage the response body there and keep internal DRAM for the Wi-Fi
    # driver.  Internal remains the fallback if PSRAM is unavailable.
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'        auto p = new \(std::nothrow\) std::array<uint8_t, ASYNC_RESPONCE_BUFF_SIZE>;',
        '        // Vandeta: PSRAM first, internal as the fallback (see patch file).\n'
        '        std::array<uint8_t, ASYNC_RESPONCE_BUFF_SIZE> *p = nullptr;\n'
        '        void *raw = heap_caps_malloc(sizeof(*p), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);\n'
        '        if (raw) p = new (raw) std::array<uint8_t, ASYNC_RESPONCE_BUFF_SIZE>;\n'
        '        if (!p) p = new (std::nothrow) std::array<uint8_t, ASYNC_RESPONCE_BUFF_SIZE>;'
    ),
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponses.cpp",
        r'#include <algorithm>',
        '#include <algorithm>\n#include <esp_heap_caps.h>'
    ),
    # Restore 2xMSS if a tree still carries the reverted 1xMSS experiment.
    # Measured on the board: 1xMSS delivered only 2,662 of 8,600 bytes on the
    # FIRST response and the link died, versus four full responses at 2xMSS.
    (
        ".pio/libdeps/*/ESPAsyncWebServer/src/WebResponseImpl.h",
        r'#define ASYNC_RESPONCE_BUFF_SIZE CONFIG_LWIP_TCP_MSS\n',
        '#define ASYNC_RESPONCE_BUFF_SIZE CONFIG_LWIP_TCP_MSS * 2\n'
    ),
]

for file_pattern, search, replace in conflicts:
    files = glob.glob(file_pattern)
    for file_path in files:
        try:
            with open(file_path, 'r') as f:
                content = f.read()

            if replace in content:
                print(f"Already patched: {file_path}")
                continue

            new_content = re.sub(search, replace, content)
            if new_content != content:
                with open(file_path, 'w') as f:
                    f.write(new_content)
                print(f"Patched: {file_path}")
        except Exception as e:
            print(f"Failed to patch {file_path}: {e}")

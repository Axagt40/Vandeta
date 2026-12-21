# Third-party data and licences

Vandeta is built on Bruce (AGPL-3.0); Bruce's own dependencies and notices are
part of the upstream tree and `LICENSE`. This file records data sets added by
Vandeta that are not upstream code.

## Universal IR remote library

* **Source:** the six universal remote libraries `tv.ir`, `ac.ir`, `fans.ir`,
  `audio.ir`, `projectors.ir` and `leds.ir` (2,858 codes, 948 KB) come from the
  IR assets in [Sor3nt/Flipper-Zero-ESP32-Port](https://github.com/Sor3nt/Flipper-Zero-ESP32-Port)
  (`applications/main/infrared/resources/infrared/assets/`), the ESP32 port of
  Flipper firmware. The signal data itself is the
  [Lucaslhm/Flipper-IRDB](https://github.com/Lucaslhm/Flipper-IRDB) collection.
* **Licence:** Flipper-IRDB is released under **CC0 1.0 Universal** (public
  domain dedication; submissions before commit `2319685` are noted as not
  covered by that grant). The `.ir` files are copied verbatim and retain their
  headers.
* **Vandeta code:** the parser, sweeps, menus and the hand-written RCA and
  NEC42 encoders in `src/modules/ir/ir_universal.{h,cpp}` are Vandeta's own
  implementation and are covered by the repository's AGPL-3.0 licence, not by
  Flipper-IRDB.

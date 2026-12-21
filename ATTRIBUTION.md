# Attribution

Vandeta is a modification of [Bruce](https://github.com/BruceDevices/firmware) by
the Bruce project and its contributors. Those credits stay in `README.md` and
`THIRD_PARTY.md`.

## A request, not a condition

The firmware is **AGPL-3.0** and nothing in this file adds to, narrows or
replaces that licence: you may use, modify and redistribute the code on the
AGPL's terms alone. What follows is what the project **asks** for - a courtesy
that keeps the lineage visible - not an extra requirement.

If you build on Vandeta, please credit it and its author in your README (or the
equivalent first-read document), in a Credits section or the footer:

```
Based on Vandeta™ by Axagt40 - https://github.com/Axagt40/Vandeta
```

Keeping the name **and the link** is the whole ask: a line in your README is
worth more than a note buried in a source file or a commit message.

## What the licence already requires (separate from the request above)

* A changed version must say that it is changed - AGPL-3.0 section 5a.
* Shipping binaries requires the corresponding source - section 6.
* The `LICENSE` file travels with the code and is not altered - section 4.

And two things sit outside the code licence: a modified build must not be
released **under** the Vandeta name or crown (`TRADEMARK.md`), and using the
firmware privately, without passing it on, needs no credit at all.

## Third-party data

The Universal IR remote libraries under `sd_files/infrared/Universal/` are the
Flipper-IRDB data set (CC0 1.0 Universal), obtained via Sor3nt's
Flipper-Zero-ESP32-Port. Details and the exact licence note are in
`THIRD_PARTY.md`.

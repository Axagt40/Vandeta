#include "backup.h"
#include "core/config.h"
#include "core/dev/build_info.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include "core/updates.h"
#include <LittleFS.h>
#include <SD.h>
#include <globals.h>
#include <time.h>
#include <vector>

static const char *BAK_ROOT = "/backups";
static const char *BAK_CONF = "/bruce.conf";

// Card trees that are not user state: the backups themselves, and the images
// Config > Updates downloads (megabytes each, and re-downloadable). Everything
// else is copied, so a restore brings back the payloads and captures too.
static const char *BAK_SKIP[] = {"/backups", "/updates"};

struct BakStats {
    uint32_t files = 0;
    uint32_t bytes = 0;
    bool aborted = false;
};

static String bakBase(const String &path) {
    int slash = path.lastIndexOf('/');
    return slash >= 0 ? path.substring(slash + 1) : path;
}

// A BACK press must survive the copy. taskInputHandler clears the key flags
// after ~75 ms, and one 4 KB card write can block longer than that, so the
// input task also latches the request into CancelRequested. Taking it clears
// both; this is the only place the copy looks for a cancel.
static bool bakCancelRequested() {
    if (!EscPress && !CancelRequested) return false;
    EscPress = false;
    CancelRequested = false;
    AnyKeyPress = false;
    SerialCmdPress = false;
    return true;
}

static bool bakSkip(const String &path) {
    for (const char *s : BAK_SKIP) {
        String skip(s);
        if (path == skip || path.startsWith(skip + "/")) return true;
    }
    return false;
}

static void bakMkdirs(FS &fs, const String &path) {
    for (int p = 1; p <= (int)path.length(); p++) {
        if (p == (int)path.length() || path[p] == '/') {
            String piece = path.substring(0, p);
            if (piece.length() > 1 && !fs.exists(piece)) fs.mkdir(piece);
        }
    }
}

static bool bakCopyFile(FS &srcFs, const String &from, FS &dstFs, const String &to, BakStats &st) {
    // The path is printed before the open: when a card read blocks (this card
    // hung the copy twice at ~20 MB), the last line names the file responsible.
    Serial.printf("[bak] open %s\n", from.c_str());
    File in = srcFs.open(from, FILE_READ);
    if (!in) return false;
    int slash = to.lastIndexOf('/');
    if (slash > 0) bakMkdirs(dstFs, to.substring(0, slash));
    File out = dstFs.open(to, FILE_WRITE);
    if (!out) {
        in.close();
        return false;
    }
    // 4 KB, static: big enough that the SPI card does sector-sized writes (a
    // 256-byte buffer copied 20 MB at ~68 KB/s), and off the stack because this
    // runs on the menu task, which has little of it left.
    static uint8_t buf[4096];
    bool ok = true;
    while (in.available()) {
        // The key flag lives ~75 ms (taskInputHandler drops anything no check()
        // consumes by then) while a 4 KB chunk takes about as long, so cancel
        // is polled here, per chunk, not only at the 2 MB progress marks: that
        // coarser check missed a single BACK tap for the whole copy.
        if (bakCancelRequested()) {
            st.aborted = true;
            break;
        }
        size_t n = in.read(buf, sizeof(buf));
        if (!n) break;
        if (out.write(buf, n) != n) {
            ok = false;
            break;
        }
        st.bytes += n;
        if (bakCancelRequested()) {
            st.aborted = true;
            break;
        }
    }
    in.close();
    out.close();
    if (!ok) dstFs.remove(to);
    return ok;
}

/// Recursive copy of `srcDir` into `dstDir`, in batches of BAK_BATCH entries:
/// the directory is opened, up to BAK_BATCH names are read, the handle is
/// closed, and only then are the files copied. Opening the write target while a
/// directory handle was still open hung the card driver mid-copy (the run stopped
/// after 17 MB), and reading every name first is not an option either - folders
/// here can hold thousands of files and the heap is ~120 KB. A fixed 128-entry
/// array did the same job before, silently truncating anything past it.
static void bakCopyTree(FS &srcFs, const String &srcDir, FS &dstFs, const String &dstDir, BakStats &st) {
    const uint32_t BAK_BATCH = 24;
    uint32_t processed = 0;
    uint32_t nextMark = st.bytes + 2 * 1024 * 1024;

    while (!st.aborted) {
        std::vector<String> names;
        std::vector<bool> isDir;
        File dir = srcFs.open(srcDir);
        if (!dir || !dir.isDirectory()) {
            Serial.printf("[bak] skip %s (cannot open)\n", srcDir.c_str());
            return;
        }

        uint32_t seen = 0;
        File e;
        while ((e = dir.openNextFile())) {
            String path = String(e.path());
            String name = bakBase(path);
            bool dirFlag = e.isDirectory();
            e.close();
            if (seen++ < processed) continue;
            if (name.length() == 0 || name == "." || name == "..") continue;
            // Only the card-root enumeration has the backup and update trees to
            // avoid. A restore copies *from* /backups, and checking the full path
            // there skipped every entry, so the restore copied nothing.
            if (srcDir == "/" && bakSkip(path)) continue;
            names.push_back(name);
            isDir.push_back(dirFlag);
            if (names.size() >= BAK_BATCH) break;
        }
        dir.close();
        if (names.empty()) return;

        for (size_t i = 0; i < names.size() && !st.aborted; i++) {
            String src = srcDir + "/" + names[i];
            String dst = dstDir + "/" + names[i];
            if (isDir[i]) {
                bakMkdirs(dstFs, dst);
                bakCopyTree(srcFs, src, dstFs, dst, st);
            } else if (bakCopyFile(srcFs, src, dstFs, dst, st)) {
                st.files++;
            }
            // Every 2 MB, not every 32 files: one large file must show movement.
            if (st.bytes >= nextMark) {
                nextMark = st.bytes + 2 * 1024 * 1024;
                displayTextLine("Copying: " + String(st.files) + " files, " + String(st.bytes / 1024) + " KB");
            }
            // Cancel is also checked per entry, so a press between two files is
            // not lost while the byte counter waits for its next 2 MB mark.
            if (!st.aborted && bakCancelRequested()) st.aborted = true;
            vTaskDelay(1);
        }
        // `seen` counts every entry read, including skipped ones; the name
        // list is shorter than that, so advancing by it would re-copy files.
        processed = seen;
    }
}

static String bakStamp() {
    time_t now = time(nullptr);
    char buf[32];
    if (now > 1600000000) {
        struct tm t;
        localtime_r(&now, &t);
        strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &t);
    } else {
        // No clock yet (a fresh boot with no NTP): millis still separates two
        // backups taken in one session, and the counter below separates boots.
        snprintf(buf, sizeof(buf), "backup-%lu", (unsigned long)(millis() / 1000));
    }
    return String(buf);
}

static int bakCountDirs() {
    File root = SD.open(BAK_ROOT);
    if (!root || !root.isDirectory()) return 0;
    int n = 0;
    File f = root.openNextFile();
    while (f) {
        if (f.isDirectory()) n++;
        f = root.openNextFile();
    }
    root.close();
    return n;
}

static void bakBackup() {
    CancelRequested = false;
    EscPress = false;
    if (!setupSdCard()) {
        displayError("No SD card", true);
        return;
    }
    if (!SD.exists(BAK_ROOT)) SD.mkdir(BAK_ROOT);

    String dir = String(BAK_ROOT) + "/" + bakStamp();
    if (SD.exists(dir)) dir += "-" + String(bakCountDirs());
    if (!SD.mkdir(dir)) {
        displayError("Cannot create backup folder", true);
        return;
    }

    BakStats st;
    displayTextLine("Backing up settings...");
 // 1. Firmware settings (LittleFS root: bruce.conf, theme.css, boot art,...).
    bakMkdirs(SD, dir + "/settings");
    bakCopyTree(LittleFS, "/", SD, dir + "/settings", st);

    // 2. Card files (payloads, captures, scripts, themes...).
    if (!st.aborted) {
        displayTextLine("Backing up card files...");
        bakMkdirs(SD, dir + "/files");
        bakCopyTree(SD, "/", SD, dir + "/files", st);
    }

    if (st.aborted) {
        // A half-copied snapshot must not look restorable: no backup.txt is written
        // (the restore list requires one) and the folder is renamed so the card
        // says why. The rename is best-effort: this card's FS reported success
        // while keeping the old name, so the missing note - written only when the
        // copy finishes - is what actually keeps a cancelled copy out of the list.
        if (!SD.rename(dir, dir + "-aborted"))
            Serial.printf("[bak] rename refused, left as %s\n", dir.c_str());
        displayWarning("Backup cancelled", true);
        return;
    }

    File note = SD.open(dir + "/backup.txt", FILE_WRITE);
    if (note) {
        note.println(String("vandeta backup ") + bakBase(dir));
        note.println(String("version: ") + String(vndVersion()));
        note.println(String("build: ") + String(vndBuildId()));
        note.println(String("files: ") + String(st.files));
        note.println(String("bytes: ") + String(st.bytes));
        note.println("aborted: 0");
        note.println("complete: 1");
        note.close();
    }
    if (st.files == 0) {
        displayWarning("Nothing to back up", true);
        return;
    }
    displaySuccess(String(st.files) + " files (" + String(st.bytes / 1024) + " KB) -> " + bakBase(dir), true);
}

static bool bakDirHas(const String &dir, const char *name) {
    return SD.exists(dir + "/" + name);
}

static void bakRestore() {
    CancelRequested = false;
    EscPress = false;
    if (!setupSdCard()) {
        displayError("No SD card", true);
        return;
    }
    File root = SD.open(BAK_ROOT);
    if (!root || !root.isDirectory()) {
        displayError("No backups on the SD card", true);
        return;
    }

    std::vector<Option> opts;
    std::vector<String> paths;
    File f = root.openNextFile();
    while (f) {
        if (f.isDirectory()) {
            String name = bakBase(String(f.path()));
            String dir = String(BAK_ROOT) + "/" + name;
            // New layout (settings/ + files/) or the older one (bruce.conf at
            // the top of the folder); both are restorable.
            // backup.txt is written last, so a folder without it is a copy
            // that was interrupted (reset, power loss) and must not be offered:
            // restoring it would look successful while dropping files.
            if (name != "." && name != ".." && !name.endsWith("-aborted") && bakDirHas(dir, "backup.txt") &&
                (bakDirHas(dir, "settings") || bakDirHas(dir, "files") || bakDirHas(dir, "bruce.conf"))) {
                paths.push_back(dir);
                opts.push_back({name, []() {}});
            }
        }
        f = root.openNextFile();
    }
    root.close();

    if (opts.empty()) {
        displayError("No usable backup found", true);
        return;
    }
    opts.push_back({"Back", []() {}});
    int pick = loopOptions(opts, MENU_TYPE_SUBMENU, "Restore backup");
    if (pick < 0 || pick >= (int)paths.size()) return;

    String dir = paths[pick];
    Serial.printf(
        "[bak] restore %s settings=%d files=%d conf=%d\n",
        dir.c_str(),
        (int)bakDirHas(dir, "settings"),
        (int)bakDirHas(dir, "files"),
        (int)bakDirHas(dir, "bruce.conf")
    );
    std::vector<Option> confirm = {{"Cancel", []() {}}, {"Restore", []() {}}};
    if (loopOptions(confirm, MENU_TYPE_SUBMENU, "Overwrite settings and files?") != 1) return;

    BakStats st;
    // Settings first, straight into LittleFS (flat namespace). A backup from
    // the first version of this menu has the files at the top of its folder,
    // and nothing but those two files may be copied into LittleFS from it.
    displayTextLine("Restoring settings...");
    if (bakDirHas(dir, "settings")) {
        bakCopyTree(SD, dir + "/settings", LittleFS, "/", st);
    } else {
        const char *legacy[] = {"/bruce.conf", "/theme.css"};
        for (const char *name : legacy) {
            if (!SD.exists(dir + name)) continue;
            if (bakCopyFile(SD, dir + name, LittleFS, name, st)) st.files++;
        }
    }

    // Then the card tree, if this backup has one.
    if (bakDirHas(dir, "files") && !st.aborted) {
        displayTextLine("Restoring card files...");
        bakCopyTree(SD, dir + "/files", SD, "", st);
    }

    // bruce.conf is mirrored to the SD root by saveFile(); keep the copies in
    // step so the next boot does not read the old one back.
    if (LittleFS.exists(BAK_CONF)) bakCopyFile(LittleFS, BAK_CONF, SD, BAK_CONF, st);

    // The copy helpers stop on BACK, so a restore can be cancelled too. It has
    // already overwritten part of the settings tree by then: say that instead
    // of reporting the partial count as a finished restore.
    if (st.aborted) {
        displayWarning("Restore cancelled (partial)", true);
        return;
    }

    std::vector<Option> restart = {{"Later", []() {}}, {"Restart now", []() {}}};
    if (loopOptions(restart, MENU_TYPE_SUBMENU, "Restart to apply?") == 1) ESP.restart();
    displaySuccess(String(st.files) + " files restored", true);
}

/// Config > Backup & Update. The update row used to be a page of its own in
/// Config; the two now share one page, update first because it is the row that
/// acts on the whole device. Only the row placement moved - updatesMenu() and
/// the backup/restore code below are the same engines as before.
void backupUpdateMenu() {
    while (true) {
        std::vector<Option> opts = {
            {"Update firmware",         updatesMenu        },
            {"Backup settings + files", bakBackup         },
            {"Restore from SD",         bakRestore        },
            {"Back",                    []() {}           },
        };
        int pick = loopOptions(opts, MENU_TYPE_SUBMENU, "Backup & Update");
        if (pick < 0 || pick == 3) return;
    }
}

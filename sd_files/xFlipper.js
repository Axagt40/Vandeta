let eventLoop = require("event_loop");
let gui = require("gui");

let loadingView = require("gui/loading");
let submenuView = require("gui/submenu");
let emptyView = require("gui/empty_screen");
let textInputView = require("gui/text_input");
let byteInputView = require("gui/byte_input");
let textBoxView = require("gui/text_box");
let dialogView = require("gui/dialog");
let filePicker = require("gui/file_picker");
let icon = require("gui/icon");
let flipper = require("flipper");

let serial = require("serial");

serial.setup("usart", 115200);

// Set by the explicit "Exit app" row only: anything else must leave the serial
// session running, so backing out of the controller does not drop the link.
let exiting = false;

function SerialCMD(cmd) {
    serial.write(cmd);
}

// The controller used to switch to a static dialog, which never redraws, so the
// page sat on its loading state forever. A submenu is a live view: it paints
// once and every chosen index is a key press on the Flipper behind it.
let views = {
    loading: loadingView.make(),
    empty: emptyView.make(),
    keyboard: textInputView.makeWith({
        header: "",
        minLength: 0,
        maxLength: 32,
        defaultText: flipper.getName(),
        defaultTextClear: true,
    }),
    helloDialog: dialogView.make(),
    bytekb: byteInputView.makeWith({
    }),
    longText: textBoxView.makeWith({
        text: "",
    }),
    controller: submenuView.makeWith({
        header: "Controller",
        items: [
            "Up",
            "Down",
            "Left",
            "Right",
            "Ok",
            "Back",
        ],
    }),
    xmenu: submenuView.makeWith({
        header: "xFlipper",
        items: [
            "Controller",
            "Terminal",
            "Send Command",
            "Exit app",
        ],
    }),
};

// Enable illegal filename symbols since we're not choosing filenames, gives more flexibility
// Not available in all firmwares, good idea to check if it is supported
if (doesSdkSupport(["gui-textinput-illegalsymbols"])) {
    views.keyboard.set("illegalSymbols", true);
}

views.helloDialog.set("text", "hshax ");

    views.helloDialog.set("left", "<<");
    views.helloDialog.set("center", "SELECT");
    views.helloDialog.set("right", ">>");

// selector
eventLoop.subscribe(views.xmenu.chosen, function (_sub, index, gui, eventLoop, views) {
    if (index === 0) {
        gui.viewDispatcher.switchTo(views.controller);
    } else if (index === 1) {
        gui.viewDispatcher.switchTo(views.empty);
    } else if (index === 2) {
        gui.viewDispatcher.switchTo(views.empty);
    } else if (index === 3) {
        // Only this row tears the link down.
        exiting = true;
        serial.end();
        eventLoop.stop();
    }
}, gui, eventLoop, views);

// D-pad: each row is one key press on the Flipper, and the controller stays up
// so the next press lands on the new screen instead of unwinding the page.
eventLoop.subscribe(views.controller.chosen, function (_sub, index, gui, views) {
    // The board's `nav` verb takes next/prev/esc/up/down/sel/nextpage/prevpage.
    // There is no "back", so the Back row used to answer "Unknown command" and
    // never left the page; SIG/ESC is the key that backs out.
    const keys = ["nav up", "nav down", "nav prev", "nav next", "nav sel", "nav esc"];
    if (index >= 0 && index < keys.length) {
        serial.write(keys[index]);
        serial.write("\n");
        delay(120);
    }
}, gui, views);

// go back after the greeting dialog
eventLoop.subscribe(views.helloDialog.input, function (_sub, button, gui, views) {
    if (button === "left") {
        serial.write("nav prev\n");
    } else if (button === "center") {
        serial.write("nav sel\n");
    } else if (button === "right") {
        serial.write("nav next\n");
    } else {
        serial.write(button);
        serial.write("\n");
    }
    delay(100);
}, gui, views);

//  when the back key is pressed
eventLoop.subscribe(gui.viewDispatcher.navigation, function (_sub, _, gui, views, eventLoop) {
    // Back out of the controller to the app menu with the link still up; only
    // "Exit app" ends the serial session.
    gui.viewDispatcher.switchTo(views.xmenu);
}, gui, views, eventLoop);

// run UI
gui.viewDispatcher.switchTo(views.xmenu);
eventLoop.run();

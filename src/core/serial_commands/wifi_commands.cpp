#include "wifi_commands.h"
#include "core/wifi/webInterface.h"
#include "core/wifi/wifi_common.h" //to return MAC addr
#include "modules/v16/v16.h"
#include <globals.h>
#if !defined(LITE_VERSION)
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "modules/wifi/sniffer.h"
#include "modules/wifi/tcp_utils.h"
#include <modules/ethernet/ARPScanner.h>
// #include "modules/wifi/responder.h"
#endif
uint32_t wifiCallback(cmd *c) {
    Command cmd(c);
    Argument statusArg = cmd.getArgument("status");
    String status = statusArg.getValue();
    status.trim();

    Argument ssidArg = cmd.getArgument("ssid");
    String ssid = ssidArg.getValue();
    ssid.trim();

    Argument pwdArg = cmd.getArgument("pwd");
    String pwd = pwdArg.getValue();
    pwd.trim();

    if (status == "pmkid" && ssid != "") {
        String sum, err;
        bool ok = v16WifiPmkid(ssid, sum, err);
        serialDevice->println(sum);
        if (!ok) serialDevice->println("ERR: " + err);
        return ok;
    }
    if (status == "harvest" && ssid != "") {
        String sum, err;
        bool ok = v16WifiHarvest(ssid, sum, err);
        serialDevice->println(sum);
        if (!ok) serialDevice->println("ERR: " + err);
        return ok;
    }
    if (status == "off") {
        wifiDisconnect();
        return true;
    } else if (status == "on") {
        if (wifiConnected) {
            serialDevice->println("Wifi already connected");
            return true;
        }
        if (wifiConnecttoKnownNet()) return true;
        wifiDisconnect();
        return _setupAP();

    } else if (status == "add" && ssid != "" && pwd != "") {
        bruceConfig.addWifiCredential(ssid, pwd);
        return true;
    } else {
        serialDevice->println(
            "Invalid status: " + status +
            "\n"
            "Possible commands: \n"
            "-> wifi off (Disconnects Wifi)\n"
            "-> wifi on  (Connects to a known Wifi network. if there's no known network, starts in AP Mode)\n"
            "-> wifi add SSID Password (adds a network to the list)"
        );
        return false;
    }
}

uint32_t webuiCallback(cmd *c) {
    Command cmd(c);

    Argument arg = cmd.getArgument("noAp");
    bool noAp = arg.isSet();

    if (cmd.getArgument("stop").isSet()) {
        if (!server) {
            serialDevice->println("Web UI is not running");
            return false;
        }
        stopWebUi();
        serialDevice->println("Web UI stopped");
        return true;
    }

    // Parentheses matter: the old expression concatenated `!noAp` into the
    // string and then tested the (always non-empty) String, so every start
    // printed "AP" even in station mode.
    //
    // The server no longer takes the panel over: the board keeps drawing its own
    // menus while the WebUI is up, which is exactly what the browser's navigator
    // mirrors. `-fg` brings back the old full-screen info page (address, user,
    // password) and its press-Esc-to-stop loop.
    if (cmd.getArgument("fg").isSet()) {
        serialDevice->println(String("Starting Web UI ") + (noAp ? "STA" : "AP"));
        serialDevice->println("Press ESC to quit");
        startWebUi(!noAp);
        return true;
    }

    startWebUi(!noAp, true);
    // Printed after the start, so the address is the one that actually came up.
    String url = WiFi.isConnected() ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
    serialDevice->println("Web UI running in the background, the panel stays live");
    serialDevice->println("  http://" + url + "/   user: " + String(bruceConfig.webUI.user));
    // Flags take a dash (SimpleCLI), like -noAp above: `webui -stop`.
    serialDevice->println("  webui -stop -> stop it   webui -fg -> info page on the panel");

    return true;
}
#if !defined(LITE_VERSION)
uint32_t scanHostsCallback(cmd *c) {
    esp_netif_t *esp_netinterface = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (esp_netinterface == nullptr) {
        Serial.println("Failed to get netif handle\nTry connecting to a network first");
        return false;
    }

    ARPScanner{esp_netinterface};

    return true;
}

uint32_t snifferCallback(cmd *c) {
    sniffer_setup();

    return true;
}

uint32_t listenTCPCallback(cmd *c) {
    if (!wifiConnected) {
        Serial.println("Connect to a WiFi first.");
        return false;
    }

    listenTcpPort();

    return true;
}
#endif
/*
uint32_t responderCallback(cmd *c) {
    if (!wifiConnected) {
        Serial.println("Connect to a WiFi first.");
        return false;
    }

    responder();

    return true;
}
*/

void createWifiCommands(SimpleCLI *cli) {
    Command webuiCmd = cli->addCommand("webui", webuiCallback);
    webuiCmd.addFlagArg("noAp");
    webuiCmd.addFlagArg("fg");   // draw the WebUI info page on the panel (old behaviour)
    webuiCmd.addFlagArg("stop"); // stop a server running in the background

    Command wifiCmd = cli->addCommand("wifi", wifiCallback);
    wifiCmd.addPosArg("status");
    wifiCmd.addPosArg("ssid", "");
    wifiCmd.addPosArg("pwd", "");

#if !defined(LITE_VERSION)

    Command ScanHostsCmd = cli->addCommand("arp", scanHostsCallback);

    Command listenTCPCmd =
        cli->addCommand("listen", listenTCPCallback); // TODO: make possible to select port to open via Serial

    Command snifferCmd =
        cli->addCommand("sniffer", snifferCallback); // TODO: be able to exit from it from Serial

#endif
    // Command responderCmd = cli->addCommand("responder", responderCallback); TODO
}

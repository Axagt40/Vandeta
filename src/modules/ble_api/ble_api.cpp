#if !defined(LITE_VERSION)
#include "ble_api.hpp"
#include <NimBLEDevice.h>
#include <core/USBSerial/USBSerial.h>
#include <globals.h>

BLE_API::BLE_API() = default;

class BLEAPICallback : public NimBLEServerCallbacks {
    BLE_API *api;

    void onConnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo) override {
        pServer->updateConnParams(connInfo.getConnHandle(), 6, 24, 0, 400); // Improve latency
    };

    void onMTUChange(uint16_t MTU, NimBLEConnInfo &connInfo) override { api->update_mtu(MTU); };

public:
    explicit BLEAPICallback(BLE_API *api) : api(api) {}
};

void BLE_API::setup() {
    // NimBLE is shared with the rest of Vandeta: Flipper Link and BLE Scan
    // initialise it too, and NimBLEDevice::init() keeps whatever GAP name was
    // set first. Companion apps look for a board called "Bruce" (the iOS
    // Remote says so explicitly), and after Flipper Link had run the name was
    // "Flipper Vandeta" - the board then existed but no app could match it.
    // Take the name back on every setup, whether or not the stack was up.
    if (!NimBLEDevice::isInitialized()) {
        NimBLEDevice::init("Bruce");
    } else if (!NimBLEDevice::setDeviceName("Bruce")) {
        Serial.println("[BLE API] could not set the GAP name");
    }
    NimBLEDevice::setPower(ESP_PWR_LVL_P9); // 9 dBm, tweak if you want

    pServer = NimBLEDevice::createServer();
    pServer->advertiseOnDisconnect(true);
    pServer->setCallbacks(new BLEAPICallback(this));

    battery_service.setup(pServer);
    serial_service.setup(pServer);
    serialDevice = &serial_service;

    BLEAdvertising *pAdvertising = pServer->getAdvertising();
    pAdvertising->reset(); // drop any advertisement a previous module queued

    // Primary packet: flags, the battery service and the 128-bit serial
    // service. A scanner that filters by service needs the serial UUID in this
    // packet - iOS in particular never matches a UUID that only lives in the
    // scan response. The name does not fit beside them, so it goes into the
    // scan response instead, which is enabled here (stock Bruce disabled it and
    // advertised the truncated "Bruc", which no name filter matches).
    BLEAdvertisementData adv;
    adv.setFlags(0x06);
    adv.addServiceUUID(NimBLEUUID((uint16_t)0x180F));
    adv.addServiceUUID(NimBLEUUID("4371ec0b-3d43-49f9-b731-7c72a4a7bb91"));
    pAdvertising->setAdvertisementData(adv);

    BLEAdvertisementData scan;
    scan.setName("Bruce");
    pAdvertising->setScanResponseData(scan);
    pAdvertising->enableScanResponse(true);
    pAdvertising->start();
}

void BLE_API::update_mtu(uint16_t mtu) {
    battery_service.setMTU(mtu);
    serial_service.setMTU(mtu);
}

void BLE_API::end() {
    battery_service.end();
    serial_service.end();
    BLEDevice::deinit();
    serialDevice = &USBserial;
}
#endif

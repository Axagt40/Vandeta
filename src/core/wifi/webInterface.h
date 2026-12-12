
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <typeinfo>

extern AsyncWebServer *server; // used to check if the webserver is running

// function defaults
String humanReadableSize(uint64_t bytes);
String listFiles(FS &fs, const String &folder);
String readLineFromFile(File myFile);

void loopOptionsWebUi();

void serveWebUIFile(AsyncWebServerRequest *request, const String &filename, const char *contentType);
void serveWebUIFile(
    AsyncWebServerRequest *request, const String &filename, const char *contentType, bool gzip,
    const uint8_t *originaFile, uint32_t originalFileSize
);
void configureWebServer();
// `background` leaves the panel alone: the server starts, nothing is drawn over
// the page that is already on screen and there is no press-Esc-to-stop loop, so
// the board keeps drawing its own menus - which is what the browser's navigator
// mirrors. Without it the old full-screen WebUI info page is shown.
void startWebUi(bool mode_ap = false, bool background = false);
void stopWebUi();
void cleanlyStopWebUiForWiFiFeature();

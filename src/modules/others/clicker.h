// AutoClicker - HID Mouse Automation Tool
// Author: Senape3000
// Version: 1.3 - hold mode with its own settings

#pragma once

// ===== PUBLIC API =====
void clicker_setup();   // Main entry point for USB clicker
void usbClickerSetup(); // Alias for USB mode
void bleClickerSetup(); // BLE mode (not yet implemented)

// ===== CONFIGURATION STRUCTURES =====

/**
 * @brief Stores all user-configurable click parameters
 *
 * This structure holds the clicking behavior settings.
 * Default values: 100ms delay, LEFT button, infinite clicks
 */
struct ClickerConfig {
    unsigned long delay_ms; // Delay between each click (milliseconds)
    int button_type;        // Mouse button: 0=LEFT, 1=RIGHT, 2=MIDDLE
    int max_clicks;         // Click limit: 0=infinite, >0=stop after N clicks
    bool hold_mode;         // false=click repeatedly, true=hold the button down

    // Hold mode settings. The button is held down for the whole run, but every
    // hold_every_s seconds it is released for hold_break_ms and pressed again,
    // so a game that ignores a key held forever sees a fresh press. They take
    // the place of Delay and Clicks on the settings screen while HOLD is
    // selected, and are edited the same way (Prev/Next).
    unsigned long hold_every_s;  // seconds between release/repress
    unsigned long hold_break_ms; // how long the button stays released

    // Constructor with sensible defaults
    ClickerConfig()
        : delay_ms(100), button_type(0), max_clicks(0), hold_mode(false), hold_every_s(120), hold_break_ms(500) {}
};

/**
 * @brief Layout configuration for dynamic screen adaptation
 *
 * All dimensions are calculated at runtime based on screen resolution
 * to ensure the GUI works on different display sizes (e.g., 135x240, 320x240)
 */
struct LayoutConfig {
    int margin;          // Horizontal margin from screen edges
    int header_height;   // Top bar height
    int item_height;     // Height of each menu item
    int button_height;   // Height of the START button
    int text_size_large; // Font size for titles (1 or 2)
    int text_size_small; // Font size for details (always 1)
    int start_y;         // Y position where menu items begin
    int item_spacing;    // Vertical gap between menu items

    // Constructor calculates values based on tftWidth/tftHeight globals
    LayoutConfig();
};

/**
 * @brief Menu item identifiers
 *
 * Used to track which item is selected and being edited
 */
enum MenuItem {
    ITEM_DELAY = 0,  // Delay configuration
    ITEM_BUTTON = 1, // Button type selection
    ITEM_CLICKS = 2, // Click count limit
    ITEM_MODE = 3,   // Click / Hold mode
    ITEM_START = 4,  // Start execution button
    NUM_ITEMS = 5    // Total number of items (for bounds checking)
};

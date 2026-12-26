#include <gtest/gtest.h>
#include "RawInputManager.h"
#include "CInputC.h"
#include "globstruct.h"
#include <xinput.h>

extern GlobStruct* g_pGlob;

// Mock functions to satisfy CInputC.cpp linker requirements in test build
void GlobExpandChecklist([[maybe_unused]] unsigned long index, [[maybe_unused]] unsigned long size) {}

TEST(RawInputTest, KeyboardInputAndMapping) {
    auto& manager = RawInputManager::GetInstance();
    manager.Clear();

    // 1. Test standard key press (VK_ESCAPE -> DIK_ESCAPE which is 0x01)
    manager.SimulateKeyboardInput(VK_ESCAPE, 0x01, false, false); // Down
    EXPECT_EQ(manager.GetKeyBuffer()[0x01], 0x80);

    // Test standard key release
    manager.SimulateKeyboardInput(VK_ESCAPE, 0x01, false, true); // Up
    EXPECT_EQ(manager.GetKeyBuffer()[0x01], 0x00);

    // 2. Test extended arrow keys (VK_UP -> DIK_UP which is 0xC8)
    manager.SimulateKeyboardInput(VK_UP, 0x48, true, false); // Down with E0 flag
    EXPECT_EQ(manager.GetKeyBuffer()[0xC8], 0x80);
    manager.SimulateKeyboardInput(VK_UP, 0x48, true, true); // Up
    EXPECT_EQ(manager.GetKeyBuffer()[0xC8], 0x00);

    // 3. Test left shift (VK_SHIFT with makeCode 0x2A -> DIK_LSHIFT)
    manager.SimulateKeyboardInput(VK_SHIFT, 0x2A, false, false); // Down
    EXPECT_EQ(manager.GetKeyBuffer()[0x2A], 0x80);

    // 4. Test right shift (VK_SHIFT with makeCode 0x36 -> DIK_RSHIFT)
    manager.SimulateKeyboardInput(VK_SHIFT, 0x36, false, false); // Down
    EXPECT_EQ(manager.GetKeyBuffer()[0x36], 0x80);

    // 5. Extended navigation / modifier / numpad / pause keys
    manager.SimulateKeyboardInput(VK_RCONTROL, 0x1D, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0x9D], 0x80);
    manager.SimulateKeyboardInput(VK_RMENU, 0x38, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xB8], 0x80);
    manager.SimulateKeyboardInput(VK_INSERT, 0x52, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xD2], 0x80);
    manager.SimulateKeyboardInput(VK_DELETE, 0x53, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xD3], 0x80);
    manager.SimulateKeyboardInput(VK_HOME, 0x47, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xC7], 0x80);
    manager.SimulateKeyboardInput(VK_END, 0x4F, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xCF], 0x80);
    manager.SimulateKeyboardInput(VK_PRIOR, 0x49, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xC9], 0x80);
    manager.SimulateKeyboardInput(VK_NEXT, 0x51, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xD1], 0x80);
    manager.SimulateKeyboardInput(VK_DIVIDE, 0x35, true, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0xB5], 0x80);
    manager.SimulateKeyboardInput(VK_NUMLOCK, 0x45, false, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0x45], 0x80);
    manager.SimulateKeyboardInput(VK_PAUSE, 0x1D, false, false, true);
    EXPECT_EQ(manager.GetKeyBuffer()[0xC5], 0x80);

    // 6. makeCode == 0 fallback via MapVirtualKeyW ('W' -> 0x11)
    manager.Clear();
    manager.SimulateKeyboardInput('W', 0, false, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0x11], 0x80);

    // 7. Windows fake-shift sentinel (VKey == 0xFF) must be ignored
    manager.Clear();
    manager.SimulateKeyboardInput(0xFF, 0x2A, false, false);
    EXPECT_EQ(manager.GetKeyBuffer()[0x2A], 0x00);
}

TEST(RawInputTest, MouseInputAccumulation) {
    auto& manager = RawInputManager::GetInstance();
    manager.Clear();

    int dx = 0, dy = 0, dz = 0;
    BYTE buttons[4] = {0};

    // Simulate mouse movements
    manager.SimulateMouseInput(10, -5, 0, 0);
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(dx, 10);
    EXPECT_EQ(dy, -5);
    EXPECT_EQ(dz, 0);

    // Accumulate movements
    manager.SimulateMouseInput(-3, 8, 0, 120);
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(dx, 7);
    EXPECT_EQ(dy, 3);
    EXPECT_EQ(dz, 120);

    // Test mouse buttons 1 & 4
    manager.SimulateMouseInput(0, 0, RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_BUTTON_4_DOWN, 0);
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(buttons[0], 0x80);
    EXPECT_EQ(buttons[3], 0x80);

    // Test mouse button release
    manager.SimulateMouseInput(0, 0, RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_BUTTON_4_UP, 0);
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(buttons[0], 0x00);
    EXPECT_EQ(buttons[3], 0x00);

    // Reset deltas
    manager.ResetMouseDeltas();
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(dx, 0);
    EXPECT_EQ(dy, 0);
    EXPECT_EQ(dz, 0);
}

TEST(RawInputTest, InitializeIdempotentAndSubclassFocusClear) {
    HWND hWnd = CreateWindowExA(0, "STATIC", "dbp_input_test", 0, 0, 0, 64, 64, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    ASSERT_NE(hWnd, nullptr);

    GlobStruct fakeGlob = {};
    fakeGlob.hWnd = hWnd;
    fakeGlob.dwWindowWidth = 64;
    fakeGlob.dwWindowHeight = 64;
    PassCoreData(&fakeGlob);

    auto& manager = RawInputManager::GetInstance();
    EXPECT_TRUE(manager.IsRegisteredFor(hWnd));

    // Held state must survive duplicate Initialize / SetupKeyboard / SetupMouse calls on same HWND.
    manager.SimulateKeyboardInput('W', 0x11, false, false);
    manager.SimulateMouseInput(0, 0, RI_MOUSE_LEFT_BUTTON_DOWN, 0);
    SetupKeyboard();
    SetupMouse();
    EXPECT_EQ(manager.GetKeyBuffer()[0x11], 0x80);
    int dx = 0, dy = 0, dz = 0;
    BYTE buttons[4] = {};
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(buttons[0], 0x80);

    // Focus loss via subclass must clear stuck keys/buttons.
    SendMessageA(hWnd, WM_KILLFOCUS, 0, 0);
    EXPECT_EQ(manager.GetKeyBuffer()[0x11], 0x00);
    manager.GetMouseState(dx, dy, dz, buttons);
    EXPECT_EQ(buttons[0], 0x00);

    // WM_ACTIVATEAPP(FALSE) must also clear stuck keys.
    manager.SimulateKeyboardInput(VK_ESCAPE, 0x01, false, false);
    SendMessageA(hWnd, WM_ACTIVATEAPP, FALSE, 0);
    EXPECT_EQ(manager.GetKeyBuffer()[0x01], 0x00);

    // SetKeyStateEx bounds check must safely reject out-of-range indices.
    SetKeyStateEx(-1, 1);
    SetKeyStateEx(256, 1);

    // Destroy triggers WM_NCDESTROY cleanup and resets target registration.
    DestroyWindow(hWnd);
    EXPECT_FALSE(manager.IsRegisteredFor(hWnd));

    Destructor();
    g_pGlob = nullptr;
}

TEST(XInputTest, GamepadMapping) {
    XINPUT_STATE state;
    ZeroMemory(&state, sizeof(XINPUT_STATE));
    DIJOYSTATE2 joyState;
    ZeroMemory(&joyState, sizeof(DIJOYSTATE2));

    // 1. Test Thumbsticks
    state.Gamepad.sThumbLX = 15000;
    state.Gamepad.sThumbLY = -12000;
    state.Gamepad.sThumbRX = -18000;
    state.Gamepad.sThumbRY = 20000;

    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.lX, 15000);
    EXPECT_EQ(joyState.lY, 12000); // Inverted Y
    EXPECT_EQ(joyState.lRx, -18000);
    EXPECT_EQ(joyState.lRy, -20000); // Inverted Y

    // 2. Test Triggers
    state.Gamepad.bLeftTrigger = 200;
    state.Gamepad.bRightTrigger = 50;

    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.lZ, 19200); // (200 - 50) * 128

    // 3. Test Buttons
    state.Gamepad.wButtons = XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_START;

    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.rgbButtons[0], 0x80); // A
    EXPECT_EQ(joyState.rgbButtons[1], 0x00); // B (not pressed)
    EXPECT_EQ(joyState.rgbButtons[5], 0x80); // Right Shoulder
    EXPECT_EQ(joyState.rgbButtons[7], 0x80); // Start

    // 4. Test D-pad POV Mapping
    // UP only -> 0 degrees (0)
    state.Gamepad.wButtons = XINPUT_GAMEPAD_DPAD_UP;
    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.rgdwPOV[0], 0);

    // DOWN + LEFT -> 225 degrees (22500)
    state.Gamepad.wButtons = XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT;
    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.rgdwPOV[0], 22500);

    // Released -> -1
    state.Gamepad.wButtons = 0;
    MapXInputToDIJoyState(state, joyState);
    EXPECT_EQ(joyState.rgdwPOV[0], 0xFFFFFFFF);
}

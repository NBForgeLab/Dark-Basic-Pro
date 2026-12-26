#pragma once
#include <windows.h>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstring>

class RawInputManager {
public:
    static RawInputManager& GetInstance() {
        static RawInputManager instance;
        return instance;
    }

    bool Initialize(HWND hWnd) {
        if (!hWnd) {
            return false;
        }
        // Idempotent when already registered for the same window: preserve live key/button state
        // (e.g. when both SetupKeyboard and SetupMouse call Initialize).
        if (m_bRegistered && m_hWnd == hWnd) {
            return true;
        }

        if (m_hWnd != hWnd) {
            Clear();
            m_bHasAbsPos = false;
            m_hWnd = hWnd;
            m_bRegistered = false;
        }

        RAWINPUTDEVICE rid[2] = {};

        // Mouse (foreground focus only: dwFlags = 0)
        rid[0].usUsagePage = 0x01;
        rid[0].usUsage = 0x02;
        rid[0].dwFlags = 0;
        rid[0].hwndTarget = hWnd;

        // Keyboard (foreground focus only: dwFlags = 0)
        rid[1].usUsagePage = 0x01;
        rid[1].usUsage = 0x06;
        rid[1].dwFlags = 0;
        rid[1].hwndTarget = hWnd;

        if (!RegisterRawInputDevices(rid, 2, sizeof(rid[0]))) {
            char buf[160];
            snprintf(buf, sizeof(buf), "[DBP_INPUT] RegisterRawInputDevices failed (hwnd=%p err=%lu)\n",
                static_cast<void*>(hWnd), GetLastError());
            OutputDebugStringA(buf);
            m_bRegistered = false;
            return false;
        }

        m_bRegistered = true;
        return true;
    }

    void ResetTarget(HWND hWnd) {
        if (m_hWnd == hWnd) {
            Clear();
            m_bHasAbsPos = false;
            m_hWnd = nullptr;
            m_bRegistered = false;
        }
    }

    void Shutdown() {
        if (m_bRegistered) {
            RAWINPUTDEVICE rid[2] = {};
            rid[0].usUsagePage = 0x01;
            rid[0].usUsage = 0x02;
            rid[0].dwFlags = RIDEV_REMOVE;
            rid[0].hwndTarget = nullptr;
            rid[1].usUsagePage = 0x01;
            rid[1].usUsage = 0x06;
            rid[1].dwFlags = RIDEV_REMOVE;
            rid[1].hwndTarget = nullptr;
            RegisterRawInputDevices(rid, 2, sizeof(rid[0]));
        }
        Clear();
        m_bHasAbsPos = false;
        m_hWnd = nullptr;
        m_bRegistered = false;
    }

    bool IsRegisteredFor(HWND hWnd) const {
        return m_bRegistered && m_hWnd == hWnd;
    }

    void ProcessInput(HRAWINPUT hRawInput) {
        if (!hRawInput) return;

        UINT dwSize = 0;
        if (GetRawInputData(hRawInput, RID_INPUT, nullptr, &dwSize, sizeof(RAWINPUTHEADER)) != 0) {
            return;
        }
        if (dwSize < sizeof(RAWINPUTHEADER) || dwSize > 4096) {
            return;
        }

        alignas(RAWINPUT) BYTE stackBuf[256];
        std::vector<BYTE> heapBuf;
        BYTE* pBuf = stackBuf;
        if (dwSize > sizeof(stackBuf)) {
            heapBuf.resize(dwSize);
            pBuf = heapBuf.data();
        }

        if (GetRawInputData(hRawInput, RID_INPUT, pBuf, &dwSize, sizeof(RAWINPUTHEADER)) != dwSize) {
            return;
        }

        const RAWINPUT* raw = reinterpret_cast<const RAWINPUT*>(pBuf);
        if (raw->header.dwType == RIM_TYPEKEYBOARD && dwSize >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
            const RAWKEYBOARD& kb = raw->data.keyboard;
            SimulateKeyboardInput(
                kb.VKey,
                kb.MakeCode,
                (kb.Flags & RI_KEY_E0) != 0,
                (kb.Flags & RI_KEY_BREAK) != 0,
                (kb.Flags & RI_KEY_E1) != 0
            );
        }
        else if (raw->header.dwType == RIM_TYPEMOUSE && dwSize >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
            const RAWMOUSE& ms = raw->data.mouse;
            const short wheelDelta = (ms.usButtonFlags & RI_MOUSE_WHEEL)
                ? static_cast<short>(ms.usButtonData)
                : 0;
            if ((ms.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
                int relX = 0;
                int relY = 0;
                if (m_bHasAbsPos) {
                    relX = ms.lLastX - m_LastAbsX;
                    relY = ms.lLastY - m_LastAbsY;
                }
                m_LastAbsX = ms.lLastX;
                m_LastAbsY = ms.lLastY;
                m_bHasAbsPos = true;
                SimulateMouseInput(relX, relY, ms.usButtonFlags, wheelDelta);
            }
            else {
                m_bHasAbsPos = false;
                SimulateMouseInput(ms.lLastX, ms.lLastY, ms.usButtonFlags, wheelDelta);
            }
        }
    }

    void SimulateKeyboardInput(USHORT vkey, USHORT makeCode, bool isE0, bool isUp, bool isE1 = false) {
        if (vkey == 0xFF) {
            // Windows fake-shift / extended-prefix sentinel packet.
            return;
        }
        const BYTE scanCode = MapVKeyToDIK(vkey, makeCode, isE0, isE1);
        if (scanCode != 0) {
            m_KeyBuffer[scanCode] = isUp ? 0x00 : 0x80;
        }
    }

    void SimulateMouseInput(int lastX, int lastY, USHORT buttonFlags, short wheelDelta) {
        m_MouseDeltaX += lastX;
        m_MouseDeltaY += lastY;
        m_MouseDeltaZ += wheelDelta;

        if (buttonFlags & RI_MOUSE_LEFT_BUTTON_DOWN)   m_MouseButtons[0] = 0x80;
        if (buttonFlags & RI_MOUSE_LEFT_BUTTON_UP)     m_MouseButtons[0] = 0x00;
        if (buttonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN)  m_MouseButtons[1] = 0x80;
        if (buttonFlags & RI_MOUSE_RIGHT_BUTTON_UP)    m_MouseButtons[1] = 0x00;
        if (buttonFlags & RI_MOUSE_MIDDLE_BUTTON_DOWN) m_MouseButtons[2] = 0x80;
        if (buttonFlags & RI_MOUSE_MIDDLE_BUTTON_UP)   m_MouseButtons[2] = 0x00;
        if (buttonFlags & RI_MOUSE_BUTTON_4_DOWN)      m_MouseButtons[3] = 0x80;
        if (buttonFlags & RI_MOUSE_BUTTON_4_UP)        m_MouseButtons[3] = 0x00;
    }

    void Clear() {
        memset(m_KeyBuffer, 0, sizeof(m_KeyBuffer));
        memset(m_MouseButtons, 0, sizeof(m_MouseButtons));
        m_MouseDeltaX = 0;
        m_MouseDeltaY = 0;
        m_MouseDeltaZ = 0;
    }

    const BYTE* GetKeyBuffer() const { return m_KeyBuffer; }

    void GetMouseState(int& dx, int& dy, int& dz, BYTE buttons[4]) const {
        dx = m_MouseDeltaX;
        dy = m_MouseDeltaY;
        dz = m_MouseDeltaZ;
        memcpy(buttons, m_MouseButtons, 4);
    }

    void ResetMouseDeltas() {
        m_MouseDeltaX = 0;
        m_MouseDeltaY = 0;
        m_MouseDeltaZ = 0;
    }

private:
    RawInputManager()
        : m_hWnd(nullptr),
          m_bRegistered(false),
          m_bHasAbsPos(false),
          m_LastAbsX(0),
          m_LastAbsY(0),
          m_MouseDeltaX(0),
          m_MouseDeltaY(0),
          m_MouseDeltaZ(0) {
        Clear();
    }

    static BYTE MapVKeyToDIK(USHORT vkey, USHORT makeCode, bool isE0, bool isE1) {
        if (isE1 || vkey == VK_PAUSE) {
            return 0xC5; // DIK_PAUSE
        }

        if (makeCode == 0 && vkey != 0) {
            const UINT mapped = MapVirtualKeyW(vkey, MAPVK_VK_TO_VSC);
            makeCode = static_cast<USHORT>(mapped & 0xFF);
        }

        switch (vkey) {
            case VK_ESCAPE:   return 0x01; // DIK_ESCAPE
            case VK_LEFT:     return 0xCB; // DIK_LEFT
            case VK_RIGHT:    return 0xCD; // DIK_RIGHT
            case VK_UP:       return 0xC8; // DIK_UP
            case VK_DOWN:     return 0xD0; // DIK_DOWN
            case VK_INSERT:   return 0xD2; // DIK_INSERT
            case VK_DELETE:   return 0xD3; // DIK_DELETE
            case VK_HOME:     return 0xC7; // DIK_HOME
            case VK_END:      return 0xCF; // DIK_END
            case VK_PRIOR:    return 0xC9; // DIK_PRIOR (Page Up)
            case VK_NEXT:     return 0xD1; // DIK_NEXT (Page Down)
            case VK_DIVIDE:   return 0xB5; // DIK_DIVIDE
            case VK_NUMLOCK:  return 0x45; // DIK_NUMLOCK
            case VK_LWIN:     return 0xDB; // DIK_LWIN
            case VK_RWIN:     return 0xDC; // DIK_RWIN
            case VK_APPS:     return 0xDD; // DIK_APPS
            case VK_RETURN:   return isE0 ? 0x9C : 0x1C; // DIK_NUMPADENTER / DIK_RETURN
            case VK_CONTROL:  return isE0 ? 0x9D : 0x1D; // DIK_RCONTROL / DIK_LCONTROL
            case VK_LCONTROL: return 0x1D; // DIK_LCONTROL
            case VK_RCONTROL: return 0x9D; // DIK_RCONTROL
            case VK_MENU:     return isE0 ? 0xB8 : 0x38; // DIK_RMENU / DIK_LMENU
            case VK_LMENU:    return 0x38; // DIK_LMENU
            case VK_RMENU:    return 0xB8; // DIK_RMENU
            case VK_LSHIFT:   return 0x2A; // DIK_LSHIFT
            case VK_RSHIFT:   return 0x36; // DIK_RSHIFT
            case VK_SHIFT:    return (makeCode == 0x36) ? 0x36 : 0x2A;
            default:          break;
        }

        BYTE dik = static_cast<BYTE>(makeCode & 0x7F);
        if (isE0 && dik != 0) {
            dik |= 0x80;
        }
        return dik;
    }

    HWND m_hWnd;
    bool m_bRegistered;
    bool m_bHasAbsPos;
    int  m_LastAbsX;
    int  m_LastAbsY;
    BYTE m_KeyBuffer[256];
    BYTE m_MouseButtons[4];
    int  m_MouseDeltaX;
    int  m_MouseDeltaY;
    int  m_MouseDeltaZ;
};

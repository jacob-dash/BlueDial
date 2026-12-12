<div align="center">

<img src="app/Assets/Logo.png" width="96" alt="BlueDial logo" />

# BlueDial

**Your iPhone's calls, texts and contacts, right on your Windows PC, over Bluetooth.**

![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0D121C)
![Language](https://img.shields.io/badge/C%2B%2B17-native%20Win32%20%2B%20WinRT-blue)
![Version](https://img.shields.io/badge/version-0.11-informational)
![Status](https://img.shields.io/badge/status-experimental-orange)

</div>

---

## What is it?

BlueDial is a small native Windows app (shown as **Phone** on Windows) that pairs with an iPhone over Bluetooth and turns the PC into a hands-free headset for it. You can:

- **Place and answer real cellular calls** from the PC, using your iPhone's carrier plan
- **Talk through your PC headset**, and optionally share PC sound (music, a browser tab) with the caller
- **Read and send texts** in a chat-bubble conversation view
- **Browse and search contacts** synced from the phone
- **Import older SMS and iMessage history** from a local, unencrypted iPhone backup (read-only)
- **Send attachments** through Bluetooth MMS or a short-lived local Wi-Fi handoff to the iPhone

It's a single ~1 MB executable with no account, no cloud service and no subscription. Everything stays on your PC.

> [!NOTE]
> BlueDial is a personal, experimental project. Apple limits what iOS exposes over Bluetooth, so some features (sent-message history, MMS) depend on what your phone shares.

## How it works

| Feature | Under the hood |
| --- | --- |
| Calls | Windows **Hands-Free Profile (HFP)** via the `Windows.ApplicationModel.Calls` phone-line APIs |
| Texts | Bluetooth **Message Access Profile (MAP)**, i.e. the iPhone's *Show Notifications* toggle |
| Contacts | Bluetooth **Phone Book Access Profile (PBAP)**, i.e. *Sync Contacts* |
| Old history | Reads `Manifest.db` / `sms.db` from an unencrypted Apple Devices backup with SQLite |
| PC audio sharing | WASAPI capture of the default mic plus per-app loopback, mixed into the 16 kHz HFP stream |
| Local storage | Optional history saved to `%LOCALAPPDATA%\BlueDial`, encrypted with Windows DPAPI for your account |

It is registered as a packaged desktop app (`AppxManifest.xml`) so Windows treats it as a real calling app. It can also run inside **Messenger Dock** as a "Phone" tab.

## Getting started

### Requirements

- Windows 10 (20348+) or Windows 11, x64, with Bluetooth
- An iPhone
- **Developer Mode** turned on (needed to register the unsigned local app package)

### Run it

1. Clone or download this repo.
2. Double-click **`Start Phone.cmd`**. It registers the app for your Windows account and launches it.
   If Windows asks for Developer Mode, the launcher opens the right settings page. Enable it and run the launcher again.
3. In the app, open the **gear icon → Bluetooth → Pair phone**, then approve the matching code on the iPhone.

### Turn on messages and contacts (on the iPhone)

**Settings → Bluetooth → (i) next to your PC**, then enable:

- **Show Notifications** for texts
- **Sync Contacts** for the address book (pick which groups to share)

## Using it

<details>
<summary><b>Calls</b></summary>

- Type a number and press **Enter** (or click **Call**).
- **Answer** / **End call** handle incoming calls.
- The audio button moves the call between the PC and the iPhone.
- **Mute microphone** pauses your outgoing audio. Incoming audio keeps playing.
- **Use PC audio** sends your default Windows microphone, plus sound from other playing apps, to the caller. BlueDial excludes its own output to avoid echo.

</details>

<details>
<summary><b>Texts</b></summary>

- Pick a conversation to see message bubbles. Scroll up or click **Earlier** for more.
- **Enter** sends and **Shift+Enter** adds a new line.
- **Edit name** sets a local label for a thread.
- "Accepted" means the iPhone took the message for sending. The phone handles delivery.

</details>

<details>
<summary><b>Importing older conversations from an iPhone backup</b></summary>

Over Bluetooth, iOS only shares recent incoming messages. To see full history, including messages you sent:

1. Connect the iPhone by USB and open **Apple Devices** on Windows.
2. Under **General**, back up to this computer with **Encrypt local backup unchecked**.
3. **Manage Backups → right-click → Show in Explorer**, then find the folder containing `Manifest.db`
   (usually `%USERPROFILE%\Apple\MobileSync\Backup\<device-id>`).
4. In BlueDial: **Settings → Import iPhone backup**, then choose that folder.

The backup is opened read-only. **Unlink backup** removes it from BlueDial again.
If *Messages in iCloud* is on, the local backup may not contain everything.

</details>

<details>
<summary><b>Attachments</b></summary>

| Route | When | Limit |
| --- | --- | --- |
| **Send** | The phone advertises Bluetooth MMS upload | 8 MiB |
| **On iPhone** | Otherwise (typical for iPhones) | 64 MiB |

**On iPhone** serves the file on your local network behind a random one-time link. Scan the QR code with the iPhone camera, download the file, then share it to Messages. The link expires after 5 minutes or when you close the window.

</details>

<details>
<summary><b>CRM call requests</b></summary>

A local CRM can ask BlueDial to get a call ready. It writes `requests\dial-<call_id>.json` into `%LOCALAPPDATA%\BlueDial\crm\`:

```json
{"call_id": 7, "number": "+12125550123", "name": "Ann Lee", "company": "Acme", "created_ms": 0, "expires_ms": 0}
```

BlueDial checks that folder every second, takes the oldest request that has not expired, brings its window forward, fills in the number and shows who it is for. **It never dials by itself**: you press **Call**. One request is handled at a time; expired or malformed files are deleted, and a request the CRM deletes before you call is withdrawn.

When that call ends (or you dial a different number, or the request expires unused), BlueDial writes `results\<call_id>.json` with `call_id`, `number`, `dialed`, `connected`, `started_ms` (null if not dialed), `connected_ms` (or null), `ended_ms` and `duration_s` (connected seconds), then deletes the request. `bluedial.alive` holds the current time in ms, rewritten every 10 seconds while BlueDial runs.

</details>

## Building from source

Requires **Visual Studio 2022 Build Tools** with *Desktop development with C++* and the Windows SDK.

```powershell
# Close the app first
powershell -File .\build.ps1          # builds app\BlueDial.exe
```

Diagnostics:

```powershell
powershell -File .\start.ps1 -Diagnose
powershell -File .\start.ps1 -ProbeConnection
.\app\BlueDial.exe --self-test
.\app\BlueDial.exe --probe-messages   # read-only MAP probe; writes counts only
```

### Project layout

```
app/            Packaged app: BlueDial.exe, AppxManifest.xml, logo, bundled Inter font
src/main.cpp    Window, UI and app lifecycle
src/
  call_audio.h, call_playback.h, app_audio_*.h, share_audio.h   Call audio routing & PC sound sharing
  messaging.h, texts.h, conversations.h, message_*.h            MAP messaging & conversation UI
  contacts.h, phonebook.h                                       PBAP contacts
  backup.h, library.h                                           iPhone backup import
  handoff.h, received_files.h                                   Wi-Fi attachment handoff
  dock.h, compact_view.h                                        Messenger Dock integration
  crm_handoff.h                                                 CRM call requests (file drop)
  vendor/qrcode/                                                Nayuki QR Code generator (MIT)
build.ps1       MSVC build script
start.ps1       Registers the app package and launches it
```

## Privacy

- No servers, telemetry or accounts. BlueDial only talks to your paired phone.
- Saved history, contact aliases and the backup path are encrypted for your Windows account (DPAPI).
- Diagnostic probes log counts and lengths, never message contents.

## Credits

- [Inter](https://rsms.me/inter/) typeface, SIL Open Font License (see `app/Assets/Fonts/LICENSE.txt`)
- [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki, MIT

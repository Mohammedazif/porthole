# Changelog

## 0.2.0 — December 8, 2026

### Added

- **Connection check (F3).** Four checks: iPhone paired, screen, Bluetooth controls and file transfers. Each shows one next step when something is wrong. **Copy diagnostics** copies a report with no names, addresses or file names.
- **Screen snip (F7).** Freeze the screen, select an area and copy it as an image or as text.
- **Several iPhones.** Every saved iPhone stays paired and can send files to the PC. Opening Porthole on an iPhone makes it the active one. If another iPhone is sharing its screen, the PC asks first.
- An iPhone that pairs again gets its name and history back.
- Send files to an iPhone from File Explorer and choose which iPhone gets them.
- Files sent to an iPhone that isn't connected wait and are sent when it connects.
- The iPhone can reach the PC at any of its addresses, including over a VPN.
- Porthole can start in the notification area when you sign in.
- Uninstall can remove Porthole's settings, pairings and history. Received files are kept.

### Changed

- Pair by scanning the QR code. **Connect manually** shows the address, code and fingerprint.
- Native Windows title bar buttons, new icons and simpler settings.
- Pointer settings apply right away.
- Clipboard sync, USB screen capture, and start at sign-in require opt-in.
- For in-app control, pair in Bluetooth settings and tap **Verify Bluetooth** in the iPhone app.
- A photo dropped in File Explorer is saved in that folder, and a file with the same name is kept.
- The log no longer records file names or paths, except in a verbose log. On Windows, it stays under 16 MB.

### Fixed

- An iPhone that pairs again is listed once.
- The window fits the screen again after it's restored.
- Sound stays in sync with the picture during screen sharing.
- Canceling on the iPhone as a file finishes is handled correctly.
- A possible crash while Porthole looks up the iPhone's name.
- Uninstalling removes Porthole from Send to.
- Linux packages include the Bluetooth descriptor. The desktop can still accept a companion connection when AirPlay discovery is unavailable.
- Queued sends and cancellation confirmations stay associated with the phone and transfer you selected.
- "Canceled" is spelled the same everywhere.

## 0.1.0 — November 29, 2026

First release.

- Screen sharing from the Porthole iPhone app over Wi-Fi, with sound. Choose where sound plays: PC, Both or iPhone.
- Bluetooth mouse and keyboard with an exact pointer, in portrait and landscape.
- Shortcuts for Home Screen, Search, App Switcher, Control Center, Notification Center, screenshots and volume.
- Files of any size in both directions, with progress, cancel and retry.
- Hold Ctrl and drag a photo or video out of the window to save the original.
- Clipboard sync for text and pictures, with clipboard history.
- Screenshots (F8) and screen recordings (F9).
- Pairing with a QR code over an encrypted connection.
- Windows Setup and packages for Ubuntu 24.04, Linux Mint 22 and Debian 13.

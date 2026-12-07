# Advanced settings

## Command-line options

| Option | What it does |
|---|---|
| `--send FILE...` | Send files to the iPhone through the Porthole window that's already open |
| `--no-bluetooth` | View only. Don't control the iPhone over Bluetooth |
| `--no-audio` | Don't play iPhone sound on the PC |
| `--audio-delay MS` | Shift PC sound against the picture, from -500 to 500 ms |
| `--relative-pointer` | Use the relative pointer instead of the exact pointer |
| `--setup` | Open controls setup when Porthole starts |
| `--diagnostics` | Show timing diagnostics and write summaries to the log |
| `--start-in-tray` | Start in the Windows notification area |
| `--autostart` | Start Porthole when you sign in to Linux |
| `--verbose` | Write more detail to the log |
| `--version` | Show the version and exit |
| `--help` | Show all options |

## Pointer modes

Porthole uses the exact pointer by default: the iPhone pointer goes to the same spot as the PC mouse, with no calibration.

The relative pointer finds the AssistiveTouch pointer in the shared screen. Use it only if the exact pointer doesn't work with your iPhone. It needs a calibration check, which you start with F2, and buttons 3–6 assigned to App Switcher, Control Center, Notification Center and Screenshot in AssistiveTouch.

After you change the pointer mode, forget Porthole in the iPhone's Bluetooth settings and pair again.

## Windows Firewall

When Porthole first opens, Windows asks whether to allow it on networks. Allow access on private networks.

With the portable version, if the iPhone still can't find or connect to the PC, run `windows-firewall.ps1` from the Porthole folder in PowerShell as administrator. It allows Porthole's ports on private networks only.

## File-offer alerts

On Windows, Porthole can alert a paired iPhone that isn't connected when a file is waiting for it. Tapping the alert opens Porthole on the iPhone so the file can be sent. This needs an iPhone app signed with Push Notifications enabled.

Set these user environment variables before you start Porthole:

| Variable | Value |
|---|---|
| `PORTHOLE_APNS_KEY_FILE` | Path to the APNs signing key (`.p8`) |
| `PORTHOLE_APNS_TEAM_ID` | Apple Developer Team ID |
| `PORTHOLE_APNS_KEY_ID` | APNs key ID |
| `PORTHOLE_APNS_TOPIC` | Bundle ID of the signed iPhone app |
| `PORTHOLE_APNS_ENVIRONMENT` | `development` or `production`, matching the signing profile |

On the iPhone, allow file notifications, then connect to the PC once. The alert carries no file names or contents.

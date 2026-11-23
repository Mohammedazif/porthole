# Porthole desktop tools and Saved PCs implementation plan

Deliver Connection Check and Screen Snip on the Windows and Linux desktop. Add Saved PCs to the iPhone companion so a user can mirror to one PC and explicitly send files to another verified PC on the local network. Ship Connection Check first, then Screen Snip. Saved PCs requires a coordinated desktop and iPhone release.

## 1. Connection Check

### What the user sees

Add **Connection Check** to the desktop device workspace and make it accessible during mirroring. Show four rows with status text, an accessible status indicator, and one next action for each failure. Keep F3 available for the existing performance metrics. Report both file-transfer directions independently within the file row.

| Check | What determines the status | Example next action |
| --- | --- | --- |
| Phone paired | The selected phone has a durable pairing. Show connected or offline based on its current authenticated companion session. | **Show pairing code** for a new phone, or **Open Porthole on iPhone** for a saved phone that is offline. |
| Screen frames | Track the selected source, the time it connected, and the last frame received and presented for that source. Distinguish waiting for the first frame, live, idle, and reconnecting. | **Start screen sharing on iPhone** when idle before sharing, or **Restart screen sharing** when the stream has failed. |
| Bluetooth controls | Read adapter availability, the current Bluetooth verification state, and the acknowledged input policy. Show when verification is complete and input is waiting for screen sharing. | **Set up Bluetooth**, **Verify on iPhone**, or **Enable mouse and keyboard**, according to the first condition blocking input. |
| File transfers | Show each direction as ready, busy, unavailable, or unchecked. Use a recent authenticated check for reachability. | **Open Porthole on iPhone**, **Update the companion**, **Check PC firewall**, or **Choose a save folder**, when the measured result supports that action. |

### Implementation

1. Add a typed status snapshot assembled by the desktop app from the selected pairing, video metrics, source state, Bluetooth verification, and file capabilities. Reset time-sensitive signals when the active pairing, connection, or source changes. Use a monotonic clock. The workspace reads this snapshot and maps status to actions from `src/ui/workspace.c` and the rules in `src/control/connection_policy.h`. [Desktop app](../src/app.c) · [Frame metrics](../src/core/metrics.h) · [Companion interface](../src/files/origin.h)
2. On **Check again**, run a bounded, versioned, zero-file probe in each supported direction. For PC-to-iPhone, query readiness on the authenticated companion, including whether the phone can prepare its receive storage. For iPhone-to-PC, ask the phone to open the authenticated inbox and check receiver readiness without creating a file. Keep probe work off the UI thread, defer it while a transfer owns the receiver, and expire old results. Older companions can report **Unchecked** with an update action. For AirPlay and USB, report source-specific state. An idle AirPlay session can legitimately deliver zero new frames. [Existing inbox](../src/files/inbox.c) · [Existing frame diagnostics](../README.md)
3. Put **Copy diagnostics** beside the checks. Generate a versioned text report from an allowlist of fields such as build version, OS family, transport, status codes, frame age, and queue or retry counts. Exclude codes, keys, tickets, pins, phone and PC names, network addresses, filenames, paths, clipboard contents, and raw logs. Write through the desktop clipboard code with the same sync suppression used for app-managed writes. [Clipboard interface](../src/files/hostclip.h)

**Acceptance.** Reproduce unpaired, paired offline, live, stalled, idle AirPlay, unverified Bluetooth, disabled controls, and blocked inbox states. Each failure has one relevant next action. Switch phones with a probe in flight and confirm the old result is discarded. Simulate a busy receiver and confirm the check leaves the upload alone. Seed sensitive strings in app state and verify the report excludes them, including with clipboard sync enabled. Verify keyboard navigation and the Windows screen reader path.

## 2. Screen Snip and local OCR

### What the user sees

Add **Screen Snip** to the mirroring toolbar. Open it on the current displayed frame and let the user select a rectangle with the mouse or adjust it with the keyboard. Show **Copy image**, **Copy text**, and **Cancel** beside the selection. Escape cancels. After copying, return to live mirroring. If OCR finds no text, keep the selection and show **No text found**. Keep **Copy image** available throughout.

### Implementation

1. Capture the last presented video frame and its visible source rectangle when the tool opens. Hold a single bounded frame reference and map the selection back to source pixels using the capture geometry. Keep the frozen view stable across resize and scaling while new frames continue to arrive. Release forwarded input before opening the tool and consume all selection input locally. Preserve the existing recording and screenshot entry points. [Video geometry](../src/ui/window.h) · [PNG crop encoder](../src/media/shot.c)
2. Encode the selected pixels in memory and copy them through the desktop clipboard. Reuse the Windows and X11 image paths. Add a Wayland image path for supported distributions, starting with a packaged `wl-copy` prototype validated on the target desktops. Report copy success after clipboard publication. Clipboard text and image writes from Snip stay local, including when companion clipboard sync is on. [Existing desktop clipboard](../src/files/hostclip.c) · [Wayland clipboard utility](https://github.com/bugaevc/wl-clipboard)
3. Run Tesseract locally on a worker with the selected pixels and an initial English language model. Start with `tessdata_fast` and an English smoke-test corpus of short UI labels, tracking numbers, and multiline text. Bound image dimensions and memory, discard results when the selection changes or the tool closes, and publish text only in response to the current **Copy text** action. Keep crop pixels and OCR output in memory. Package the OCR runtime and model with full builds, including a provenance and dependency check. Minimal builds and missing-model states still support **Copy image**. Tesseract supports a shared Windows and Linux implementation, and Microsoft documents a package-identity requirement for `Windows.Media.Ocr`. [Tesseract C API](https://github.com/tesseract-ocr/tesseract/blob/main/include/tesseract/capi.h) · [Tesseract models](https://tesseract-ocr.github.io/tessdoc/Data-Files.html) · [Microsoft OCR documentation](https://learn.microsoft.com/en-us/uwp/api/windows.media.ocr)

**Acceptance.** Compare copied pixels against known portrait and landscape frames with letterboxing, an active crop, and high-DPI scaling. Rotate or disconnect while selecting and verify the frozen image stays tied to the original frame. Confirm keyboard selection, cancellation, and zero forwarded phone input. Paste images into native apps on Windows, X11, and supported Wayland desktops. Verify OCR with the PC offline. Exercise no-text, missing-model, large-image, and cancel-during-recognition paths, and verify the clipboard stays local with sync enabled.

## 3. Saved PCs on iPhone

### What the user sees

Add **Saved PCs** inside **Connect**, with **Add PC**, **Rename**, and **Forget**. Keep one selected PC for screen sharing, clipboard, and Bluetooth verification. Show one explicit destination picker in **Share → Porthole**. The review displays the verified PC name and selected files, with **Send to [PC name]** as the confirmation. A PC that is offline stays selectable for a reachability check and offers **Try again** if unavailable. Retrying a batch keeps its original destination. Sharing a file to a different PC leaves the active mirror and clipboard session on the selected PC.

### Pairing storage and migration

1. Replace the singleton saved-PC record with a versioned registry keyed by the existing stable pairing ID and pinned identity. Keep the active companion session separate from saved metadata. Store the user-visible name and last verified address with the profile. Use Bonjour only to find candidate addresses and verify the saved pin before updating the address. Keep widget snapshots in their existing container with aggregate status.
2. Migrate `peer.json` atomically on first launch. Preserve the existing stable ID, Keychain account, active selection, and pending batches so the phone can reconnect without pairing again. Handle missing App Group data, a failed registry write, and interrupted migration explicitly. Put the new logic in `porthole-phone/Shared/TrustedPeer.swift` and the app pairing store. Update connection routing in `PortholePull/PullClient.swift` and `ContentView.swift`. [Companion repository](https://github.com/Mohammedazif/porthole-phone)

### File authorization and destination review

1. Prototype an upload-only grant on a signed iPhone before building the destination picker. Provision the grant from an already verified companion connection and bind it to the saved phone profile on that PC. The Share extension uses it to obtain a bounded, revocable inbox authorization on pinned TLS. Scope the authorization to file upload on port 47733. Apply the existing inbox framing, authentication deadlines, staging limits, and receipt checks. Keep full pairing credentials private to the app. Give the app and Share extension access to upload grants through a dedicated Keychain access group and explicitly set access groups so existing credentials retain their access. [Apple Keychain sharing](https://developer.apple.com/documentation/security/sharing-access-to-keychain-items-among-a-collection-of-apps)
2. Add the upload authorization to the desktop inbox with explicit pairing identity on transfer events. Use the pairing store in `src/files/paired_phones.c` to route history, notifications, resumable state, and receipts, including when another phone is active on the PC. Apply revocation on desktop Forget or re-pair. On iPhone Forget, cancel that profile's pending work, delete its local grant, and request revocation when the PC is reachable. Keep the existing session tickets for the screen and other companion channels. [Inbox receiver](../src/files/inbox.c)
3. Wire the picker into `PortholeShare/ShareViewController.swift`. Bind a reviewed batch to its selected pairing ID and pin before opening the upload. Display the destination throughout progress and retry. A change of destination returns to review as a new send. Keep resumed offsets and receipts bound to the original pairing, including when the user shares the same stopped file again. The app and Share extension reuse the same outbound journal and ticket rules. A legacy PC can still receive through its existing active companion session when selected.

**Acceptance.** Pair Home and Work, restart the phone, and switch between the saved PCs without pairing again. While mirroring to Home, select Work in the Share Sheet and confirm only Work receives the file. Repeat from a cold app launch and after the Work PC changes address. Interrupt a transfer, select the same file again, and confirm it resumes on Work and creates one saved copy. Verify offline, denied Local Network access, expired grant, changed certificate, revoked pairing, duplicate display names, and mixed versions. Using an upload grant for screen, clipboard, Bluetooth, or another PC must fail. Verify rollback and migration with fixtures in the existing single-PC pairing and queued-transfer formats. Run the Share Sheet and Broadcast paths on a signed physical iPhone with the provisioned entitlements.

## Delivery sequence

| Milestone | Deliverable | Exit check |
| --- | --- | --- |
| Baseline | Capture matching desktop and companion revisions and confirm the current secure pairing, mirroring, and resume flows. Use a matching branch in the companion repo for implementation. | Desktop tests and a signed iPhone run establish the baseline. |
| Connection Check | Desktop panel and allowlisted report, followed by the paired file reachability check. | Status, recovery actions, privacy, and mixed-version tests pass. |
| Screen Snip | Frozen-frame selection and image copy, followed by local OCR and runtime packaging. | Pixel, input, clipboard, and offline OCR checks pass on the supported desktop packages. |
| Saved PCs | Signed upload authorization prototype, then registry migration, then Share Sheet destination selection. | Two real PCs and a signed iPhone pass the destination, resume, and revocation scenarios. |

Use the existing Linux and Windows CI suites, portable Swift tests, and the companion’s `NATIVE-VALIDATION.md` when recording results. Run the Windows installer and portable build on Windows, test Linux clipboard behavior in native sessions, and exercise the signed app and extensions on the minimum supported iOS version and a current iPhone. Keep each milestone independently reviewable and record the exact phone and desktop revisions used for paired checks.

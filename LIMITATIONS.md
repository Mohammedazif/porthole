# Known limitations

## Connection

- The PC and the iPhone must be on the same network, or able to reach each other over a VPN.
- On Windows, the network must be set to **Private**.
- Screen sharing stops when the iPhone locks.
- A USB connection isn't available yet.

## Several iPhones

- Several iPhones can be paired and can all send files to the PC. Screen sharing, mouse and keyboard, clipboard sync and files sent to the iPhone work with one active iPhone at a time.

## Mouse and keyboard

- The PC's Bluetooth adapter must support Bluetooth LE peripheral mode. Support for ordinary Bluetooth accessories isn't enough.
- On the iPhone, AssistiveTouch must be on and Dwell Control off.
- The mouse wheel scrolls by swiping. Flicks and multi-touch gestures, such as pinch to zoom, aren't supported.
- Double-tap to zoom in Photos may not work.
- After you change the pointer mode, forget Porthole in the iPhone's Bluetooth settings and pair again.

## Screen sharing

- Some streaming apps block their video from being shared.
- Porthole shows only what the iPhone shares. Some apps show different content on an external screen.

## Photos

- Ctrl+drag takes one photo or video at a time. To send several, select them in Photos on the iPhone, tap **Share** and choose **Porthole**.
- Ctrl+drag works only with photos and videos from the iPhone's photo library.
- If Porthole can't tell which photo is on screen, choose it on the iPhone with **Choose original**.

## Clipboard

- Clipboard history on the PC keeps up to 100 items and 32 MiB.

## Screen snip

- Copy text recognizes English only.
- On Linux, Copy text needs the `tesseract-ocr` and `tesseract-ocr-eng` packages. On Wayland, Copy image needs `wl-clipboard`.

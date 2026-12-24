iPod Accessory Protocol library, imported from https://github.com/oandrew/ipod
(commit 3762132, MIT, see LICENSE).

Changes against upstream:

- payloads with variable length fields (every string reply of the display
  remote lingo, for one) are encoded instead of silently sent empty
- packets of 253..256 bytes use the long header, truncated packets are
  rejected instead of causing a panic
- payload types for play status notifications, protocol version and name
- the canned extended/display remote handlers are gone, `../iapsrv` answers
  these with the state of the Bluetooth player
- no dependencies outside the standard library
